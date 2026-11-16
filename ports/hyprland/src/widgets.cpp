#include "common.hpp"
#include "drag.hpp"
#include "window_box.hpp"

#include <hyprland/src/config/supplementary/executor/Executor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <fstream>
#include <optional>
#include <regex>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace ultrabolic {

    namespace {

        constexpr int  kDefaultWidth  = 320;
        constexpr int  kDefaultHeight = 200;
        constexpr auto kLaunchTimeout = std::chrono::milliseconds(4000);

        using WindowPtr = Desktop::View::CWindow*;

        struct SSlot {
            PHLWINDOWREF original;
            PHLWINDOWREF widget;
            WindowPtr    originalRaw = nullptr;
            WindowPtr    widgetRaw   = nullptr;
            bool         atRight     = false;
            int          baseWidth   = kDefaultWidth;
            int          baseHeight  = kDefaultHeight;
            std::string  command;
            std::chrono::steady_clock::time_point createdAt{};
            bool         focused = false;
        };

        struct SPending {
            PHLWINDOWREF original;
            WindowPtr    originalRaw = nullptr;
            std::string  token;
            std::string  command;
            int          width    = kDefaultWidth;
            int          height   = kDefaultHeight;
            int          centreY  = 0;
            bool         atRight  = false;
            std::chrono::steady_clock::time_point deadline;
        };

        std::vector<SSlot>       g_slots;
        std::optional<SPending>  g_pending;
        PHLWINDOWREF             g_restoreFocus;
        uint64_t                 g_tokenCounter = 0;

        struct SAbandonedToken {
            std::string                           token;
            std::chrono::steady_clock::time_point until;
        };
        std::vector<SAbandonedToken> g_abandoned;

        void abandonPending() {
            if (!g_pending)
                return;
            g_abandoned.push_back({g_pending->token, std::chrono::steady_clock::now() + std::chrono::seconds(10)});
            g_pending.reset();
        }

        void pruneAbandoned() {
            const auto NOW = std::chrono::steady_clock::now();
            std::erase_if(g_abandoned, [NOW](const SAbandonedToken& entry) { return entry.until <= NOW; });
        }

        bool takeAbandoned(const std::string& token) {
            pruneAbandoned();
            const auto IT = std::ranges::find(g_abandoned, token, &SAbandonedToken::token);
            if (IT == g_abandoned.end())
                return false;
            g_abandoned.erase(IT);
            return true;
        }

        struct SDwell {
            PHLWINDOWREF                          window;
            bool                                  active = false;
            double                                push   = 0.0;
            std::chrono::steady_clock::time_point started{};
        };

        SDwell              g_dwell;
        SP<CEventLoopTimer> g_dwellTimer;
        SP<CEventLoopTimer> g_superviseTimer;

        // The event loop keeps its own strong reference to every timer added
        // with addTimer(). Dropping only our reference leaves the timer (and
        // its std::function, whose code lives in this plugin) alive in
        // Hyprland's timer list. If the plugin is unloaded before that list is
        // nudged, destroying the timer calls into unmapped plugin code and
        // takes Hyprland down. Always hand the timer back explicitly.
        void stopSuperviseTimer() {
            stopTimer(g_superviseTimer);
        }

        void stopDwellTimer() {
            stopTimer(g_dwellTimer);
        }

        void resetDwell() {
            g_dwell = {};
            stopDwellTimer();
        }

        void ensureSuperviseTimer() {
            if (g_superviseTimer || !g_pEventLoopManager)
                return;

            // Hover growth is driven by the client's minimum-size request. A
            // min-size change does not necessarily damage the output, so the
            // frame tick cannot be relied on to notice it. Poll at 10 Hz while
            // a widget exists.
            g_superviseTimer = Hyprutils::Memory::makeShared<CEventLoopTimer>(
                std::chrono::milliseconds(100),
                [](SP<CEventLoopTimer> self, void*) {
                    if (g_unloading)
                        return;
                    widgetsTick();
                    if (g_superviseTimer && (!g_slots.empty() || g_pending || !g_abandoned.empty()))
                        self->updateTimeout(std::chrono::milliseconds(100));
                },
                nullptr);
            g_pEventLoopManager->addTimer(g_superviseTimer);
        }

        bool matches(const std::string& pattern, const std::string& text) {
            if (pattern.empty())
                return true;
            try {
                return std::regex_search(text, std::regex(pattern, std::regex::icase));
            } catch (const std::regex_error&) {
                return false;
            }
        }

        std::string processName(PHLWINDOW window) {
            if (!window)
                return {};
            const pid_t PID = window->backend().pid();
            if (PID <= 0)
                return {};

            std::ifstream comm(std::format("/proc/{}/comm", PID));
            std::string   name;
            if (comm && std::getline(comm, name))
                return name;
            return {};
        }

        const SWidgetRule* matchRule(PHLWINDOW window) {
            if (!window || !g_cfg.widgetEnabled)
                return nullptr;

            for (const SWidgetRule& rule : g_cfg.widgetRules) {
                if (!matches(rule.appId, window->metadata().appID()) || !matches(rule.title, window->metadata().title()))
                    continue;
                if (!rule.process.empty() && !matches(rule.process, processName(window)))
                    continue;
                return &rule;
            }
            return nullptr;
        }

        SSlot* slotForOriginal(WindowPtr original) {
            for (SSlot& slot : g_slots) {
                if (slot.originalRaw == original)
                    return &slot;
            }
            return nullptr;
        }

        SSlot* slotForWidget(WindowPtr widget) {
            for (SSlot& slot : g_slots) {
                if (slot.widgetRaw == widget)
                    return &slot;
            }
            return nullptr;
        }

        bool atStashEdge(PHLWINDOW window, PHLMONITOR monitor, bool& atLeft, bool& atRight) {
            atLeft  = false;
            atRight = false;
            if (!window || !monitor)
                return false;

            const CBox DRAWN = windowDrawnBoxAtGoal(window, visualScale(window));
            const SUsableEdges EDGES = horizontalUsable(monitor);
            const double LOCAL_LEFT = DRAWN.x - monitor->m_position.x;
            const double LOCAL_RIGHT = DRAWN.x + DRAWN.w - monitor->m_position.x;
            const double TOLERANCE = g_cfg.widgetEdgeThreshold;

            atLeft  = EDGES.clampLeft && LOCAL_LEFT <= EDGES.left + TOLERANCE;
            atRight = EDGES.clampRight && LOCAL_RIGHT >= EDGES.right - TOLERANCE;

            // The switch is deliberate: some part of the drawn window must
            // still be on the monitor.
            const bool ON_MONITOR = LOCAL_RIGHT > 0.0 && LOCAL_LEFT < monitor->m_size.x;
            return (atLeft || atRight) && ON_MONITOR;
        }

        double detachDistance(PHLMONITOR monitor, bool atRight) {
            if (!monitor)
                return 0.0;
            const SBands BANDS = bandsPx(monitor->m_size.x);
            const double BAND = atRight ? BANDS.right : BANDS.left;
            return std::max(1.0, BAND * g_cfg.widgetDetachFraction);
        }

        // A card dimension is a logical-pixel size, never larger than the
        // monitor. This is the only place a double size becomes an int.
        int cardDimension(double value, double limit) {
            if (std::isnan(value))
                return 1;
            return static_cast<int>(std::round(std::clamp(value, 1.0, std::max(1.0, limit))));
        }

        double stashEdgeX(PHLMONITOR monitor, bool atRight) {
            const SUsableEdges EDGES = horizontalUsable(monitor);
            return monitor->m_position.x + (atRight ? EDGES.right : EDGES.left);
        }

        std::pair<int, int> widgetBaseSize(const SWidgetRule& rule, PHLMONITOR monitor) {
            const double LIMIT_W = monitor ? monitor->m_size.x : kDefaultWidth;
            const double LIMIT_H = monitor ? monitor->m_size.y : kDefaultHeight;
            return {cardDimension(rule.width > 0 ? rule.width : kDefaultWidth, LIMIT_W),
                    cardDimension(rule.height > 0 ? rule.height : kDefaultHeight, LIMIT_H)};
        }

        void revealOriginal(PHLWINDOW original) {
            if (!original)
                return;
            original->setHidden(false);
            clearWindowScaleOverride(original);
        }

        void placeAtCardCentre(PHLWINDOW original, const CBox& cardBox) {
            const CBox FIELD = windowFieldBox(original);
            if (FIELD.w <= 0 || FIELD.h <= 0)
                return;
            if (const auto TARGET = original->layoutTarget()) {
                const CBox CONTENT = original->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                if (CONTENT.w <= 0 || CONTENT.h <= 0)
                    return;

                const double TLX = FIELD.x - CONTENT.x;
                const double TLY = FIELD.y - CONTENT.y;
                const double BRX = (FIELD.x + FIELD.w) - (CONTENT.x + CONTENT.w);
                const double BRY = (FIELD.y + FIELD.h) - (CONTENT.y + CONTENT.h);
                const Vector2D CENTRE = cardBox.middle();
                TARGET->setPositionGlobal(CBox{CENTRE.x - FIELD.w / 2.0 + TLX, CENTRE.y - FIELD.h / 2.0 + TLY, FIELD.w - TLX - BRX,
                                               FIELD.h - TLY - BRY});
                TARGET->warpPositionSize();
            }
        }

        void pinWidget(PHLWINDOW widget, PHLMONITOR monitor, bool atRight, int centreY, int width, int height) {
            if (!widget || !monitor)
                return;

            // Widgets render at 1:1 (see visualScale()), so the real box is the
            // drawn box. Pin the outer edge directly instead of solving a field
            // fixed point.
            const double EDGE = stashEdgeX(monitor, atRight);
            const double X = atRight ? EDGE - width : EDGE;

            const auto TARGET = widget->layoutTarget();
            if (!TARGET)
                return;

            const double MIN_CENTRE = monitor->m_position.y + height / 2.0;
            const double MAX_CENTRE = monitor->m_position.y + monitor->m_size.y - height / 2.0;
            const double CENTRE     = MAX_CENTRE < MIN_CENTRE ? (MIN_CENTRE + MAX_CENTRE) / 2.0
                                                              : std::clamp(static_cast<double>(centreY), MIN_CENTRE, MAX_CENTRE);

            TARGET->setPositionGlobal(CBox{X, CENTRE - height / 2.0, static_cast<double>(width), static_cast<double>(height)});
            TARGET->warpPositionSize();
        }

        // `activate` raises and focuses the restored original. Restores caused
        // by a config reload or a global disable must not steal focus.
        void restoreSlot(SSlot& slot, bool activate) {
            const auto ORIGINAL = slot.original.lock();
            const auto WIDGET   = slot.widget.lock();

            dbg(std::format("widget: restore original={} widget={:x}", ORIGINAL ? ORIGINAL->metadata().appID() : "gone",
                            reinterpret_cast<uintptr_t>(WIDGET.get())));

            if (ORIGINAL) {
                if (ORIGINAL->mapped() && WIDGET && WIDGET->mapped())
                    placeAtCardCentre(ORIGINAL, windowFieldBox(WIDGET));

                revealOriginal(ORIGINAL);
                if (ORIGINAL->mapped() && !g_unloading && activate) {
                    Desktop::windowState()->raise(ORIGINAL);
                    if (Desktop::focusState())
                        Desktop::focusState()->fullWindowFocus(ORIGINAL, Desktop::FOCUS_REASON_NEW_WINDOW);
                }
            }

            if (WIDGET && WIDGET->mapped())
                WIDGET->sendClose();

            if (g_pHyprRenderer) {
                if (ORIGINAL)
                    g_pHyprRenderer->damageWindow(ORIGINAL);
                if (WIDGET)
                    g_pHyprRenderer->damageWindow(WIDGET);
            }
        }

        void closeWidgetFor(SSlot& slot) {
            const auto WIDGET = slot.widget.lock();
            if (WIDGET && WIDGET->mapped())
                WIDGET->sendClose();
        }

        void beginLaunch(PHLWINDOW original, const SWidgetRule& rule, bool atRight, int centreY) {
            const std::string TOKEN = std::format("ultrabolic-{}-{}", static_cast<long long>(getpid()), ++g_tokenCounter);

            const auto   MONITOR = original->m_monitor.lock();
            const auto [WIDTH, HEIGHT] = widgetBaseSize(rule, MONITOR);

            SPending pending{
                .original    = original,
                .originalRaw = original.get(),
                .token       = TOKEN,
                .command     = rule.command,
                .width       = WIDTH,
                .height      = HEIGHT,
                .centreY     = centreY,
                .atRight     = atRight,
                .deadline    = std::chrono::steady_clock::now() + kLaunchTimeout,
            };

            // The exec rule makes the widget float (and not steal focus) from
            // its first map. Without it the client briefly maps as a tiled
            // window, which makes Hyprland re-arrange the other windows before
            // finishLaunch() floats it.
            std::string command = "[float;no_initial_focus] ULTRABOLIC_WIDGET_TOKEN=" + TOKEN + " ";
            if (const pid_t PID = original->backend().pid(); PID > 0)
                command += std::format("ULTRABOLIC_WIDGET_PID={} ", PID);
            command += std::format("ULTRABOLIC_WIDGET_WIDTH={} ULTRABOLIC_WIDGET_HEIGHT={} ", pending.width, pending.height);
            command += rule.command;

            dbg(std::format("widget: launch app={} atRight={} centreY={} size={}x{}", original->metadata().appID(), atRight, centreY,
                            pending.width, pending.height));

            g_pending = std::move(pending);
            if (!Config::Supplementary::executor()->spawn(command)) {
                g_pending.reset();
                return;
            }

            // The deadline and the slot reconciliation are driven by the
            // supervisor timer; it must run while a launch is pending, even if
            // the client never maps.
            ensureSuperviseTimer();
        }

        bool maybeLaunchWidget(PHLWINDOW window, PHLMONITOR monitor) {
            if (!window || !monitor || !g_enabled || !g_cfg.widgetEnabled || g_cfg.widgetRules.empty())
                return false;
            if (!fieldCandidate(window) || window->isHidden())
                return false;
            if (slotForOriginal(window.get()) != nullptr)
                return false;
            if (g_pending)
                return false;

            bool atLeft = false;
            bool atRight = false;
            if (!atStashEdge(window, monitor, atLeft, atRight))
                return false;

            const SWidgetRule* RULE = matchRule(window);
            if (!RULE)
                return false;

            const CBox DRAWN = windowDrawnBoxAtGoal(window, visualScale(window));
            dbg(std::format("widget: switch app={} drawn={}x{}+{}+{} scale={:.3f} edge={}", window->metadata().appID(), DRAWN.w, DRAWN.h,
                            DRAWN.x, DRAWN.y, visualScale(window), atRight ? "right" : "left"));
            beginLaunch(window, *RULE, atRight, static_cast<int>(std::lround(DRAWN.middle().y)));
            return true;
        }

        void evaluateWidgetDwell(PHLWINDOW window, PHLMONITOR monitor, double pushX) {
            if (g_unloading)
                return;

            const auto RESET = [&] { resetDwell(); };

            if (!window || !monitor || !g_enabled || !g_cfg.widgetEnabled || g_cfg.widgetRules.empty()) {
                RESET();
                return;
            }
            if (!fieldCandidate(window) || window->isHidden() || slotForWidget(window.get()) != nullptr || slotForOriginal(window.get()) != nullptr) {
                RESET();
                return;
            }
            if (g_pending) {
                RESET();
                return;
            }

            bool atLeft = false;
            bool atRight = false;
            if (!atStashEdge(window, monitor, atLeft, atRight)) {
                RESET();
                return;
            }

            const bool AT_RIGHT = atRight;
            // The fit cap pins the drawn outer edge to the usable edge, so the
            // smallest reachable scale at the stash edge is the global minimum.
            const double MIN_SCALE = minScale();
            const double PUSH = AT_RIGHT ? pushX : -pushX;
            const double REQUIRED_PUSH = std::max(1.0, monitor->m_size.x * g_cfg.widgetPushFraction);

            if (visualScale(window) > MIN_SCALE + 0.01) {
                RESET();
                return;
            }

            if (PUSH < REQUIRED_PUSH) {
                RESET();
                return;
            }

            // Rule matching compiles regular expressions, so run it only after
            // the cheap edge, scale and push gates pass.
            if (!matchRule(window)) {
                RESET();
                return;
            }

            const auto NOW = std::chrono::steady_clock::now();
            if (!g_dwell.active || g_dwell.window.lock() != window) {
                g_dwell.window  = window;
                g_dwell.active  = true;
                g_dwell.push    = pushX;
                g_dwell.started = NOW;

                stopDwellTimer();
                // Motion stops while the pointer is held still, so arm a real
                // timer for the dwell instead of waiting for the next tick.
                g_dwellTimer = Hyprutils::Memory::makeShared<CEventLoopTimer>(
                    std::chrono::milliseconds(g_cfg.widgetDwellMs),
                    [](SP<CEventLoopTimer> self, void*) {
                        stopDwellTimer();
                        if (g_unloading)
                            return;
                        const auto WINDOW = g_dwell.window.lock();
                        if (WINDOW && g_dwell.active)
                            evaluateWidgetDwell(WINDOW, WINDOW->m_monitor.lock(), g_dwell.push);
                    },
                    nullptr);
                if (g_pEventLoopManager)
                    g_pEventLoopManager->addTimer(g_dwellTimer);
                return;
            }

            g_dwell.push = pushX;
            const auto HELD = std::chrono::duration_cast<std::chrono::milliseconds>(NOW - g_dwell.started).count();
            if (HELD < g_cfg.widgetDwellMs)
                return;

            resetDwell();
            maybeLaunchWidget(window, monitor);
        }

        void finishLaunch(SPending& pending, PHLWINDOW widget) {
            const auto ORIGINAL = pending.original.lock();
            if (!ORIGINAL || !ORIGINAL->mapped() || !widget || !widget->mapped() || widget == ORIGINAL) {
                if (widget && widget->mapped())
                    widget->sendClose();
                g_pending.reset();
                return;
            }

            // The launch started while the window was at the edge. If it moved
            // away before the widget mapped, abandon the switch and close the
            // late widget instead of hiding a window that is no longer there.
            bool atLeft = false;
            bool atRight = false;
            const auto MONITOR = ORIGINAL->m_monitor.lock();
            if (!atStashEdge(ORIGINAL, MONITOR, atLeft, atRight)) {
                dbg(std::format("widget: launch abandoned original={} left edge", ORIGINAL->metadata().appID()));
                widget->sendClose();
                g_pending.reset();
                return;
            }

            if (!widget->isFloating()) {
                if (const auto TARGET = widget->layoutTarget())
                    TARGET->setFloating(true);
            }

            if (MONITOR)
                pinWidget(widget, MONITOR, atRight, pending.centreY, pending.width, pending.height);
            else if (const auto TARGET = widget->layoutTarget()) {
                TARGET->setPositionGlobal(CBox{0, 0, static_cast<double>(pending.width), static_cast<double>(pending.height)});
                TARGET->warpPositionSize();
            }

            clearWindowScaleOverride(ORIGINAL);
            ORIGINAL->setHidden(true);

            // The source window is gone from the gesture. End the drag before
            // focusing the card: dragEnd() re-focuses its target, which is the
            // hidden original. Handing the active move over to the widget made
            // the first post-map motion jitter the card inward and immediately
            // swap it back.
            if (dragSession().kind == EDragKind::Move && dragSession().window.lock() == ORIGINAL) {
                dragSession().reset();
                if (g_layoutManager && g_layoutManager->dragController())
                    g_layoutManager->dragController()->dragEnd();
            }

            Desktop::windowState()->raise(widget);
            if (Desktop::focusState())
                Desktop::focusState()->fullWindowFocus(widget, Desktop::FOCUS_REASON_NEW_WINDOW);

            ensureSuperviseTimer();
            g_slots.push_back(SSlot{.original      = ORIGINAL,
                                    .widget        = widget,
                                    .originalRaw   = ORIGINAL.get(),
                                    .widgetRaw     = widget.get(),
                                    .atRight       = atRight,
                                    .baseWidth     = pending.width,
                                    .baseHeight    = pending.height,
                                    .command       = pending.command,
                                    .createdAt     = std::chrono::steady_clock::now(),
                                    .focused       = true});

            const bool AT_RIGHT = atRight;
            g_pending.reset();

            if (g_pHyprRenderer) {
                g_pHyprRenderer->damageWindow(ORIGINAL);
                g_pHyprRenderer->damageWindow(widget);
            }

            dbg(std::format("widget: up original={} widget={:x} atRight={}", ORIGINAL->metadata().appID(), reinterpret_cast<uintptr_t>(widget.get()), AT_RIGHT));
        }

        bool widgetLeavingStash(PHLWINDOW widget, PHLMONITOR monitor, double margin) {
            if (!widget || !monitor)
                return false;
            const SSlot* const SLOT = slotForWidget(widget.get());
            if (!SLOT)
                return false;

            const CBox DRAWN = windowDrawnBoxAtGoal(widget, visualScale(widget));
            const double EDGE = stashEdgeX(monitor, SLOT->atRight);
            const double PULLED = SLOT->atRight ? EDGE - (DRAWN.x + DRAWN.w) : DRAWN.x - EDGE;
            return PULLED >= margin;
        }

        bool widgetUnstashed(PHLWINDOW widget, PHLMONITOR monitor) {
            const SSlot* const SLOT = slotForWidget(widget.get());
            if (!SLOT)
                return false;
            return widgetLeavingStash(widget, monitor, detachDistance(monitor, SLOT->atRight));
        }

        // Pull a widget far enough out of the stash and it becomes the real
        // window under the same cursor. The existing drag is ended and a move
        // drag of the restored original is started at the current pointer, so
        // the gesture continues without a second press.
        bool switchBackDuringDrag(SSlot& slot, PHLWINDOW widget, PHLMONITOR monitor) {
            const auto ORIGINAL = slot.original.lock();
            if (!ORIGINAL || !ORIGINAL->mapped() || !g_layoutManager || !g_layoutManager->dragController())
                return false;

            const CBox WIDGET_DRAWN = windowDrawnBoxAtGoal(widget, visualScale(widget));
            revealOriginal(ORIGINAL);
            placeAtCardCentre(ORIGINAL, WIDGET_DRAWN);
            if (Desktop::focusState())
                Desktop::focusState()->fullWindowFocus(ORIGINAL, Desktop::FOCUS_REASON_CLICK);

            // Do not leave the card behind: it is replaced by the real window
            // for the rest of the gesture.
            widget->setHidden(true);
            widget->sendClose();

            dbg(std::format("widget: swap under cursor original={} widget={:x}", ORIGINAL->metadata().appID(),
                            reinterpret_cast<uintptr_t>(widget.get())));

            std::erase_if(g_slots, [raw = widget.get()](const SSlot& entry) { return entry.widgetRaw == raw; });
            dragSession().reset();

            auto& controller = g_layoutManager->dragController();
            controller->dragEnd();
            controller->dragBegin(ORIGINAL->layoutTarget(), MBIND_MOVE);

            if (g_pHyprRenderer) {
                g_pHyprRenderer->damageWindow(widget);
                g_pHyprRenderer->damageWindow(ORIGINAL);
            }

            return true;
        }

        // A config reload should not destroy a healthy widget just because a
        // size or unrelated rule field changed. Re-match the original; keep the
        // card when the command is unchanged and update its base size. A
        // removed rule, a disabled feature or a new command restores first.
        void reconcileWidgetRules() {
            if (!g_cfg.widgetEnabled || g_cfg.widgetRules.empty()) {
                if (!g_slots.empty())
                    widgetsRestoreAll();
                return;
            }

            for (size_t index = 0; index < g_slots.size();) {
                SSlot&     slot     = g_slots[index];
                const auto ORIGINAL = slot.original.lock();
                const auto DROP     = [&] {
                    const WindowPtr RAW = slot.widgetRaw;
                    restoreSlot(slot, false);
                    std::erase_if(g_slots, [RAW](const SSlot& entry) { return entry.widgetRaw == RAW; });
                };

                if (!ORIGINAL || !ORIGINAL->mapped()) {
                    DROP();
                    continue;
                }

                const SWidgetRule* RULE = matchRule(ORIGINAL);
                if (!RULE || RULE->command != slot.command) {
                    DROP();
                    continue;
                }

                const auto         MONITOR     = ORIGINAL->m_monitor.lock();
                const SUsableEdges EDGES       = MONITOR ? horizontalUsable(MONITOR) : SUsableEdges{};
                const bool         SIDE_EXISTS = MONITOR && (slot.atRight ? EDGES.clampRight : EDGES.clampLeft);
                if (!SIDE_EXISTS) {
                    DROP();
                    continue;
                }

                const auto [WIDTH, HEIGHT] = widgetBaseSize(*RULE, MONITOR);
                if (WIDTH != slot.baseWidth || HEIGHT != slot.baseHeight) {
                    dbg(std::format("widget: rule resize {:x} {}x{} -> {}x{}", reinterpret_cast<uintptr_t>(slot.widgetRaw), slot.baseWidth,
                                    slot.baseHeight, WIDTH, HEIGHT));
                    slot.baseWidth  = WIDTH;
                    slot.baseHeight = HEIGHT;
                }
                ++index;
            }
        }

        void repinWidget(SSlot& slot) {
            const auto WIDGET = slot.widget.lock();
            if (!WIDGET || !WIDGET->mapped())
                return;
            if (const auto MONITOR = WIDGET->m_monitor.lock()) {
                const Vector2D SIZE    = WIDGET->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                const int      centreY = static_cast<int>(std::lround(windowDrawnBoxAtGoal(WIDGET, visualScale(WIDGET)).middle().y));
                pinWidget(WIDGET, MONITOR, slot.atRight, centreY, cardDimension(SIZE.x, MONITOR->m_size.x),
                          cardDimension(SIZE.y, MONITOR->m_size.y));
            }
        }

    } // namespace

    void widgetsConfigChanged() {
        reconcileWidgetRules();

        // A pending launch keeps running only while its rule still matches:
        // otherwise the spawned client would map as a stray window.
        if (g_pending) {
            const auto         ORIGINAL = g_pending->original.lock();
            const SWidgetRule* RULE     = ORIGINAL ? matchRule(ORIGINAL) : nullptr;
            if (!RULE || RULE->command != g_pending->command)
                abandonPending();
        }

        widgetsTick();
    }

    bool widgetsIsWidget(PHLWINDOW window) {
        return window && slotForWidget(window.get()) != nullptr;
    }

    double visualScale(PHLWINDOW window) {
        // Widgets are readable cards, not miniature previews of a client.
        // Field-scaling them made the text blurry and let them grow/shrink
        // while being moved. Keep them at their authored size.
        return widgetsIsWidget(window) ? 1.0 : windowScale(window);
    }

    void widgetsRaise(PHLWINDOW window) {
        if (!window || !widgetsIsWidget(window))
            return;
        Desktop::windowState()->raise(window);
        if (g_pHyprRenderer)
            g_pHyprRenderer->damageWindow(window);
        dbg(std::format("widget: hover raise {:x}", reinterpret_cast<uintptr_t>(window.get())));
    }

    void widgetsDragBegin(PHLWINDOW window) {
        auto& DRAG  = dragSession();
        DRAG.widget = window && slotForWidget(window.get()) != nullptr;
        resetDwell();
    }

    void widgetsDragMotion(PHLWINDOW window, double pushX) {
        auto& DRAG = dragSession();
        if (!window || DRAG.kind != EDragKind::Move || DRAG.window.lock() != window)
            return;
        if (!g_cfg.widgetEnabled && !DRAG.widget)
            return;

        const auto MONITOR = window->m_monitor.lock();
        if (DRAG.widget) {
            resetDwell();
            SSlot* slot = slotForWidget(window.get());
            if (slot && widgetLeavingStash(window, MONITOR, detachDistance(MONITOR, slot->atRight))) {
                const SUsableEdges EDGES = horizontalUsable(MONITOR);
                const CBox DRAWN = windowDrawnBoxAtGoal(window, visualScale(window));
                dbg(std::format("widget: detach widget drawnRight={:.1f} usableRight={:.1f} pull={:.1f} need={:.1f}",
                                DRAWN.x + DRAWN.w, MONITOR ? MONITOR->m_position.x + EDGES.right : 0.0,
                                MONITOR ? (MONITOR->m_position.x + EDGES.right) - (DRAWN.x + DRAWN.w) : 0.0,
                                detachDistance(MONITOR, slot->atRight)));
                switchBackDuringDrag(*slot, window, MONITOR);
            }
            return;
        }

        evaluateWidgetDwell(window, MONITOR, pushX);
    }

    void widgetsDragEnded() {
        auto& DRAG = dragSession();
        if (DRAG.kind != EDragKind::Move)
            return;

        const auto WINDOW = DRAG.window.lock();
        resetDwell();
        const bool WAS_WIDGET = DRAG.widget;

        if (!WINDOW || !WINDOW->mapped())
            return;

        const auto MONITOR = WINDOW->m_monitor.lock();
        if (!MONITOR)
            return;

        if (WAS_WIDGET || slotForWidget(WINDOW.get()) != nullptr) {
            SSlot* slot = slotForWidget(WINDOW.get());
            if (!slot)
                return;
            if (widgetUnstashed(WINDOW, MONITOR)) {
                const WindowPtr RAW = slot->widgetRaw;
                restoreSlot(*slot, true);
                std::erase_if(g_slots, [RAW](const SSlot& entry) { return entry.widgetRaw == RAW; });
                if (g_pHyprRenderer)
                    g_pHyprRenderer->damageWindow(WINDOW);
            } else {
                // A widget has one home: the outer edge of its slot. A drag
                // that stays in the stash (or a plain nudge) snaps back.
                repinWidget(*slot);
            }
            return;
        }

        // Releasing is not a trigger: the push + dwell state must have already
        // fired during the drag.
    }

    void widgetsWindowOpened(PHLWINDOW window) {
        if (!window || !window->mapped())
            return;
        if (!g_pending && g_abandoned.empty())
            return;

        // Correlate the launched view by the environment token. This avoids
        // adopting an unrelated window that maps during the launch window.
        const auto ENV = window->getEnv();
        const auto IT  = ENV.find("ULTRABOLIC_WIDGET_TOKEN");
        if (IT == ENV.end())
            return;

        if (!g_pending || IT->second != g_pending->token) {
            // A launch that timed out or was abandoned may still map. Close it
            // instead of leaving a stray floating window on screen.
            if (takeAbandoned(IT->second))
                window->sendClose();
            return;
        }

        if (window.get() == g_pending->originalRaw || window == g_pending->original.lock())
            return;

        finishLaunch(*g_pending, window);
    }

    void widgetsWindowFocused(PHLWINDOW window) {
        for (SSlot& slot : g_slots)
            slot.focused = slot.widget.lock() == window;
    }

    void widgetsWindowDestroyed(Desktop::View::CWindow* window) {
        if (!window)
            return;

        if (g_pending && g_pending->originalRaw == window) {
            abandonPending();
            return;
        }

        if (SSlot* asOriginal = slotForOriginal(window); asOriginal != nullptr) {
            closeWidgetFor(*asOriginal);
            std::erase_if(g_slots, [window](const SSlot& entry) { return entry.originalRaw == window; });
            return;
        }

        if (SSlot* asWidget = slotForWidget(window); asWidget != nullptr) {
            const auto ORIGINAL = asWidget->original.lock();
            const bool hadFocus = asWidget->focused;
            if (ORIGINAL) {
                revealOriginal(ORIGINAL);
                if (hadFocus)
                    g_restoreFocus = ORIGINAL;
            }
            std::erase_if(g_slots, [window](const SSlot& entry) { return entry.widgetRaw == window; });
        }
    }

    void widgetsTick() {
        if (g_unloading)
            return;

        if (!g_slots.empty() || g_pending || !g_abandoned.empty())
            ensureSuperviseTimer();

        if (!g_enabled || !g_cfg.widgetEnabled) {
            if (!g_slots.empty())
                widgetsRestoreAll();
            abandonPending();
        }

        pruneAbandoned();

        if (g_pending && std::chrono::steady_clock::now() > g_pending->deadline)
            abandonPending();

        if (g_restoreFocus) {
            const auto ORIGINAL = g_restoreFocus.lock();
            g_restoreFocus = {};
            if (ORIGINAL && ORIGINAL->mapped() && !ORIGINAL->isHidden() && Desktop::focusState())
                Desktop::focusState()->fullWindowFocus(ORIGINAL, Desktop::FOCUS_REASON_NEW_WINDOW);
        }

        for (size_t index = 0; index < g_slots.size();) {
            SSlot&     slot     = g_slots[index];
            const auto ORIGINAL = slot.original.lock();
            const auto WIDGET   = slot.widget.lock();

            const bool ORIGINAL_ALIVE = ORIGINAL && ORIGINAL->mapped() && fieldCandidate(ORIGINAL);
            const bool WIDGET_ALIVE   = WIDGET && WIDGET->mapped() && !WIDGET->isHidden();

            if (ORIGINAL_ALIVE && WIDGET_ALIVE) {
                // A widget must always be floating. A client that mapped or
                // was moved while the layout owned it would otherwise be
                // positioned by the tiler and could not be pinned or raised.
                if (!WIDGET->isFloating()) {
                    if (const auto TARGET = WIDGET->layoutTarget())
                        TARGET->setFloating(true);
                }

                // A card may ask for a larger size on hover (via its minimum
                // size request) and release it on leave. Enforce the requested
                // minimum, but keep the outer edge pinned so growth goes
                // inward instead of off-screen. The first 300 ms are reserved
                // for the widget's own first-map size request, which is then
                // normalised to the rule's base size.
                const bool DRAGGING = dragSession().kind == EDragKind::Move && dragSession().window.lock() == WIDGET;
                if (!DRAGGING) {
                    const auto AGE = std::chrono::steady_clock::now() - slot.createdAt;

                    if (const auto MONITOR = WIDGET->m_monitor.lock()) {
                        const double LIMIT_W = MONITOR->m_size.x;
                        const double LIMIT_H = MONITOR->m_size.y;
                        double       wantedW = slot.baseWidth;
                        double       wantedH = slot.baseHeight;

                        if (AGE > std::chrono::milliseconds(300)) {
                            if (const auto MIN = WIDGET->minSize()) {
                                wantedW = std::max(wantedW, MIN->x);
                                wantedH = std::max(wantedH, MIN->y);
                            }
                        }

                        // Hyprland reports an unset maximum as a huge double.
                        // A bound at or beyond the monitor cannot apply to a
                        // card, so it is not a constraint.
                        if (const auto MAX = WIDGET->maxSize()) {
                            if (MAX->x >= 1.0 && MAX->x < LIMIT_W)
                                wantedW = std::min(wantedW, MAX->x);
                            if (MAX->y >= 1.0 && MAX->y < LIMIT_H)
                                wantedH = std::min(wantedH, MAX->y);
                        }

                        const int targetW = cardDimension(wantedW, LIMIT_W);
                        const int targetH = cardDimension(wantedH, LIMIT_H);

                        // Compare against the box pinWidget writes for an ungrouped
                        // card. Comparing the content size with a wide tolerance
                        // ignored small rule changes and left cards grown after a
                        // small hover.
                        const CBox LAYOUT = WIDGET->layoutBox();
                        const bool SIZE_MISMATCH = std::abs(LAYOUT.w - targetW) > 2.0 || std::abs(LAYOUT.h - targetH) > 2.0;

                        // A client-side resize can keep the centre instead of the
                        // outer edge. Re-pin whenever the real frame no longer sits
                        // on the usable edge, even when the size already matches.
                        const double EDGE  = stashEdgeX(MONITOR, slot.atRight);
                        const double OUTER = slot.atRight ? LAYOUT.x + LAYOUT.w : LAYOUT.x;
                        const bool   OFF_EDGE = std::abs(OUTER - EDGE) > 2.0;

                        if (SIZE_MISMATCH || OFF_EDGE) {
                            const int centreY = static_cast<int>(std::lround(windowDrawnBoxAtGoal(WIDGET, visualScale(WIDGET)).middle().y));
                            pinWidget(WIDGET, MONITOR, slot.atRight, centreY, targetW, targetH);
                            if (g_pHyprRenderer)
                                g_pHyprRenderer->damageWindow(WIDGET);
                        }
                    }
                }
                ++index;
                continue;
            }

            // The original can stop being floating/fullscreen-safe while the
            // card is shown. It is still hidden, so clear the flag even when it
            // is not currently mapped; otherwise a later remap stays hidden
            // with no slot left to restore it.
            if (ORIGINAL)
                revealOriginal(ORIGINAL);
            closeWidgetFor(slot);
            const WindowPtr ORIGINAL_RAW = slot.originalRaw;
            const WindowPtr WIDGET_RAW   = slot.widgetRaw;
            std::erase_if(g_slots, [ORIGINAL_RAW, WIDGET_RAW](const SSlot& entry) {
                return entry.originalRaw == ORIGINAL_RAW && entry.widgetRaw == WIDGET_RAW;
            });
        }

        if (g_slots.empty() && !g_pending && g_abandoned.empty())
            stopSuperviseTimer();
    }

    void widgetsRestoreAll() {
        stopSuperviseTimer();
        resetDwell();
        for (SSlot& slot : g_slots)
            restoreSlot(slot, false);
        g_slots.clear();
        if (g_unloading) {
            g_pending.reset();
            g_abandoned.clear();
        } else
            abandonPending();
        g_restoreFocus = {};
    }

} // namespace ultrabolic
