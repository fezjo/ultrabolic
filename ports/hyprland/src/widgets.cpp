#include "common.hpp"
#include "window_box.hpp"

#include <hyprland/src/config/supplementary/executor/Executor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>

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
        std::vector<WindowPtr>   g_suppressed;
        PHLWINDOWREF             g_restoreFocus;
        PHLWINDOWREF             g_dragWindow;
        bool                     g_dragActive   = false;
        bool                     g_dragIsWidget = false;
        bool                     g_rulesValid   = false;
        bool                     g_lastEnabled  = false;
        std::vector<SWidgetRule> g_lastRules;
        uint64_t                 g_tokenCounter = 0;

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
        void stopTimer(SP<CEventLoopTimer>& timer) {
            if (!timer)
                return;
            timer->cancel();
            if (g_pEventLoopManager)
                g_pEventLoopManager->removeTimer(timer);
            timer.reset();
        }

        void stopSuperviseTimer() {
            stopTimer(g_superviseTimer);
        }

        void stopDwellTimer() {
            stopTimer(g_dwellTimer);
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
                    if (g_superviseTimer && (!g_slots.empty() || g_pending))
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

        CBox drawnBox(PHLWINDOW window) {
            const CBox FIELD = windowFieldBox(window);
            const double SCALE = windowScale(window);
            return CBox{FIELD.x + (1.0 - SCALE) * FIELD.w / 2.0, FIELD.y + (1.0 - SCALE) * FIELD.h / 2.0, FIELD.w * SCALE,
                        FIELD.h * SCALE};
        }

        bool atStashEdge(PHLWINDOW window, PHLMONITOR monitor, bool& atLeft, bool& atRight) {
            atLeft  = false;
            atRight = false;
            if (!window || !monitor)
                return false;

            const CBox DRAWN = drawnBox(window);
            const SBands BANDS = bandsPx(monitor->m_size.x);
            const SUsableEdges EDGES = horizontalUsable(monitor);
            const double LOCAL_LEFT = DRAWN.x - monitor->m_position.x;
            const double LOCAL_RIGHT = DRAWN.x + DRAWN.w - monitor->m_position.x;
            const double TOLERANCE = g_cfg.widgetEdgeThreshold;

            atLeft  = BANDS.left > 0.5 && LOCAL_LEFT <= EDGES.left + TOLERANCE;
            atRight = BANDS.right > 0.5 && LOCAL_RIGHT >= EDGES.right - TOLERANCE;

            // The switch is deliberate: some part of the drawn window must
            // still be on the monitor.
            const bool ON_MONITOR = LOCAL_RIGHT > 0.0 && LOCAL_LEFT < monitor->m_size.x;
            return (atLeft || atRight) && ON_MONITOR;
        }

        // The smallest scale this particular window can reach while its drawn
        // outer edge is pinned to the usable stash edge. For a wide window the
        // centre stays well inside the stash, so this equilibrium is above the
        // global edge_scale. The switch must wait for this value, not just for
        // "touching the side".
        double minimumScaleAtEdge(PHLWINDOW window, PHLMONITOR monitor, bool atRight) {
            if (!window || !monitor)
                return 1.0;

            const CBox FIELD = windowFieldBox(window);
            if (FIELD.w <= 0.5)
                return 1.0;

            const SUsableEdges EDGES = horizontalUsable(monitor);
            const double EDGE = atRight ? EDGES.right : EDGES.left;
            double       scale = math::minScale(g_cfg.shape, monitor->m_size.x);

            for (int iteration = 0; iteration < 24; ++iteration) {
                const double CENTRE = atRight ? EDGE - FIELD.w * scale / 2.0 : EDGE + FIELD.w * scale / 2.0;
                const double NEXT = math::effectiveScaleAt(g_cfg.shape, CENTRE, monitor->m_size.x, FIELD.w, EDGES.left, EDGES.right,
                                                          EDGES.clampLeft, EDGES.clampRight);
                if (std::abs(NEXT - scale) < 1e-4) {
                    scale = NEXT;
                    break;
                }
                scale = NEXT;
            }

            return scale;
        }

        double detachDistance(PHLMONITOR monitor, bool atRight) {
            if (!monitor)
                return 0.0;
            const SBands BANDS = bandsPx(monitor->m_size.x);
            const double BAND = atRight ? BANDS.right : BANDS.left;
            return std::max(1.0, BAND * g_cfg.widgetDetachFraction);
        }

        void suppress(WindowPtr window) {
            if (window && std::ranges::find(g_suppressed, window) == g_suppressed.end())
                g_suppressed.push_back(window);
        }

        void unsuppressIfClear(PHLWINDOW window, PHLMONITOR monitor) {
            if (!window)
                return;
            bool atLeft = false;
            bool atRight = false;
            if (atStashEdge(window, monitor, atLeft, atRight))
                return;
            std::erase(g_suppressed, window.get());
        }

        void pinWidget(PHLWINDOW widget, PHLMONITOR monitor, bool atRight, int centreY, int width, int height) {
            if (!widget || !monitor)
                return;

            // Widgets render at 1:1 (see windowScale()), so the real box is the
            // drawn box. Pin the outer edge directly instead of solving a field
            // fixed point.
            const SUsableEdges EDGES = horizontalUsable(monitor);
            const double EDGE = monitor->m_position.x + (atRight ? EDGES.right : EDGES.left);
            const double X = atRight ? EDGE - width : EDGE;

            const auto TARGET = widget->layoutTarget();
            if (!TARGET)
                return;

            TARGET->setPositionGlobal(CBox{X, static_cast<double>(centreY - height / 2), static_cast<double>(width), static_cast<double>(height)});
            TARGET->warpPositionSize();
        }

        void restoreSlot(SSlot& slot) {
            const auto ORIGINAL = slot.original.lock();
            const auto WIDGET   = slot.widget.lock();

            dbg(std::format("widget: restore original={} widget={:x}", ORIGINAL ? ORIGINAL->metadata().appID() : "gone",
                            reinterpret_cast<uintptr_t>(WIDGET.get())));

            if (ORIGINAL && ORIGINAL->mapped()) {
                if (WIDGET && WIDGET->mapped()) {
                    const CBox WIDGET_BOX = windowFieldBox(WIDGET);
                    const CBox ORIGINAL_BOX = windowFieldBox(ORIGINAL);
                    if (ORIGINAL_BOX.w > 0 && ORIGINAL_BOX.h > 0) {
                        const Vector2D CENTRE = WIDGET_BOX.middle();
                        if (const auto TARGET = ORIGINAL->layoutTarget()) {
                            TARGET->setPositionGlobal(CBox{CENTRE.x - ORIGINAL_BOX.w / 2.0, CENTRE.y - ORIGINAL_BOX.h / 2.0, ORIGINAL_BOX.w,
                                                           ORIGINAL_BOX.h});
                            TARGET->warpPositionSize();
                        }
                    }
                }
                ORIGINAL->setHidden(false);
                if (!g_unloading) {
                    Desktop::windowState()->raise(ORIGINAL);
                    if (Desktop::focusState())
                        Desktop::focusState()->fullWindowFocus(ORIGINAL, Desktop::FOCUS_REASON_NEW_WINDOW);
                }
                suppress(ORIGINAL.get());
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

            SPending pending{
                .original    = original,
                .originalRaw = original.get(),
                .token       = TOKEN,
                .command     = rule.command,
                .width       = rule.width > 0 ? rule.width : kDefaultWidth,
                .height      = rule.height > 0 ? rule.height : kDefaultHeight,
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
            if (!Config::Supplementary::executor()->spawn(command))
                g_pending.reset();
        }

        bool maybeLaunchWidget(PHLWINDOW window, PHLMONITOR monitor) {
            if (!window || !monitor || !g_enabled || !g_cfg.widgetEnabled || g_cfg.widgetRules.empty())
                return false;
            if (!window->isFloating() || window->isHidden() || Fullscreen::controller()->isFullscreen(window))
                return false;
            if (slotForOriginal(window.get()) != nullptr)
                return false;
            if (g_pending && g_pending->originalRaw == window.get())
                return false;
            if (std::ranges::find(g_suppressed, window.get()) != g_suppressed.end())
                return false;

            bool atLeft = false;
            bool atRight = false;
            if (!atStashEdge(window, monitor, atLeft, atRight))
                return false;

            const SWidgetRule* RULE = matchRule(window);
            if (!RULE)
                return false;

            const CBox DRAWN = drawnBox(window);
            dbg(std::format("widget: switch app={} drawn={}x{}+{}+{} scale={:.3f} edge={}", window->metadata().appID(), DRAWN.w, DRAWN.h,
                            DRAWN.x, DRAWN.y, windowScale(window), atRight ? "right" : "left"));
            beginLaunch(window, *RULE, atRight, static_cast<int>(std::lround(DRAWN.middle().y)));
            return true;
        }

        void evaluateWidgetDwell(PHLWINDOW window, PHLMONITOR monitor, double pushX) {
            if (g_unloading)
                return;

            const auto RESET = [&] {
                if (!g_dwell.active || g_dwell.window.lock() == window) {
                    g_dwell = {};
                    stopDwellTimer();
                }
            };

            if (!window || !monitor || !g_enabled || !g_cfg.widgetEnabled || g_cfg.widgetRules.empty()) {
                RESET();
                return;
            }
            if (!window->isFloating() || window->isHidden() || Fullscreen::controller()->isFullscreen(window)
                || slotForWidget(window.get()) != nullptr || slotForOriginal(window.get()) != nullptr) {
                RESET();
                return;
            }
            if (g_pending && g_pending->originalRaw == window.get()) {
                RESET();
                return;
            }
            if (std::ranges::find(g_suppressed, window.get()) != g_suppressed.end() || !matchRule(window)) {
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
            const double MIN_SCALE = minimumScaleAtEdge(window, monitor, AT_RIGHT);
            const double PUSH = AT_RIGHT ? pushX : -pushX;
            const double REQUIRED_PUSH = std::max(1.0, monitor->m_size.x * g_cfg.widgetPushFraction);

            if (windowScale(window) > MIN_SCALE + 0.01) {
                RESET();
                return;
            }

            if (PUSH < REQUIRED_PUSH) {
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

            g_dwell = {};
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

            const auto TARGET = widget->layoutTarget();
            if (TARGET) {
                TARGET->setPositionGlobal(CBox{0, 0, static_cast<double>(pending.width), static_cast<double>(pending.height)});
                TARGET->warpPositionSize();
            }

            if (MONITOR)
                pinWidget(widget, MONITOR, pending.atRight, pending.centreY, pending.width, pending.height);

            ORIGINAL->setHidden(true);
            Desktop::windowState()->raise(widget);
            if (Desktop::focusState())
                Desktop::focusState()->fullWindowFocus(widget, Desktop::FOCUS_REASON_NEW_WINDOW);

            ensureSuperviseTimer();
            g_slots.push_back(SSlot{.original      = ORIGINAL,
                                    .widget        = widget,
                                    .originalRaw   = ORIGINAL.get(),
                                    .widgetRaw     = widget.get(),
                                    .atRight       = pending.atRight,
                                    .baseWidth     = pending.width,
                                    .baseHeight    = pending.height,
                                    .command       = pending.command,
                                    .createdAt     = std::chrono::steady_clock::now()});

            // The source window is gone from the gesture. End the drag instead
            // of handing it to the widget: widgets are pinned, and a fresh
            // press on the card is what starts the reverse swap. Handing the
            // active move over made the first post-map motion jitter the card
            // inward and immediately swap it back.
            if (g_dragActive && g_dragWindow.lock() == ORIGINAL) {
                g_dragActive   = false;
                g_dragWindow   = {};
                g_dragIsWidget = false;
                if (g_layoutManager && g_layoutManager->dragController())
                    g_layoutManager->dragController()->dragEnd();
            }

            g_pending.reset();

            if (g_pHyprRenderer) {
                g_pHyprRenderer->damageWindow(ORIGINAL);
                g_pHyprRenderer->damageWindow(widget);
            }

            dbg(std::format("widget: up original={} widget={:x} atRight={}", ORIGINAL->metadata().appID(), reinterpret_cast<uintptr_t>(widget.get()),
                            pending.atRight));
        }

        bool widgetLeavingStash(PHLWINDOW widget, PHLMONITOR monitor, double margin) {
            if (!widget || !monitor)
                return false;
            const SSlot* const SLOT = slotForWidget(widget.get());
            if (!SLOT)
                return false;

            const SUsableEdges EDGES = horizontalUsable(monitor);
            const CBox DRAWN = drawnBox(widget);
            const double EDGE = monitor->m_position.x + (SLOT->atRight ? EDGES.right : EDGES.left);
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

            const CBox WIDGET_DRAWN = drawnBox(widget);
            const CBox ORIGINAL_FIELD = windowFieldBox(ORIGINAL);
            const Vector2D CENTRE = WIDGET_DRAWN.middle();

            ORIGINAL->setHidden(false);
            if (const auto TARGET = ORIGINAL->layoutTarget()) {
                TARGET->setPositionGlobal(
                    CBox{CENTRE.x - ORIGINAL_FIELD.w / 2.0, CENTRE.y - ORIGINAL_FIELD.h / 2.0, ORIGINAL_FIELD.w, ORIGINAL_FIELD.h});
                TARGET->warpPositionSize();
            }
            if (Desktop::focusState())
                Desktop::focusState()->fullWindowFocus(ORIGINAL, Desktop::FOCUS_REASON_CLICK);

            // Do not leave the card behind: it is replaced by the real window
            // for the rest of the gesture.
            widget->setHidden(true);
            widget->sendClose();

            dbg(std::format("widget: swap under cursor original={} widget={:x}", ORIGINAL->metadata().appID(),
                            reinterpret_cast<uintptr_t>(widget.get())));

            std::erase_if(g_slots, [&slot](const SSlot& entry) { return &entry == &slot; });
            g_dragActive = false;
            g_dragWindow = {};
            g_dragIsWidget = false;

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

            for (auto it = g_slots.begin(); it != g_slots.end();) {
                const auto ORIGINAL = it->original.lock();
                if (!ORIGINAL || !ORIGINAL->mapped()) {
                    restoreSlot(*it);
                    it = g_slots.erase(it);
                    continue;
                }

                const SWidgetRule* RULE = matchRule(ORIGINAL);
                if (!RULE || RULE->command != it->command) {
                    restoreSlot(*it);
                    it = g_slots.erase(it);
                    continue;
                }

                const int WIDTH  = RULE->width > 0 ? RULE->width : kDefaultWidth;
                const int HEIGHT = RULE->height > 0 ? RULE->height : kDefaultHeight;
                if (WIDTH != it->baseWidth || HEIGHT != it->baseHeight) {
                    dbg(std::format("widget: rule resize {:x} {}x{} -> {}x{}", reinterpret_cast<uintptr_t>(it->widgetRaw), it->baseWidth,
                                    it->baseHeight, WIDTH, HEIGHT));
                    it->baseWidth  = WIDTH;
                    it->baseHeight = HEIGHT;
                }
                ++it;
            }
        }

        void repinWidget(SSlot& slot) {
            const auto WIDGET = slot.widget.lock();
            if (!WIDGET || !WIDGET->mapped())
                return;
            if (const auto MONITOR = WIDGET->m_monitor.lock()) {
                const Vector2D SIZE = WIDGET->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                const int      centreY = static_cast<int>(std::lround(drawnBox(WIDGET).middle().y));
                pinWidget(WIDGET, MONITOR, slot.atRight, centreY, static_cast<int>(SIZE.x), static_cast<int>(SIZE.y));
            }
        }

    } // namespace

    void widgetsConfigChanged() {
        widgetsTick();
    }

    bool widgetsIsWidget(PHLWINDOW window) {
        return window && slotForWidget(window.get()) != nullptr;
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
        g_dragWindow   = window;
        g_dragActive   = window != nullptr;
        g_dragIsWidget = window && slotForWidget(window.get()) != nullptr;
        g_dwell        = {};
        if (window && !g_dragIsWidget) {
            // A new drag is deliberate, so it clears the suppression left by a
            // restore. Checking the edge instead would strand windows wider than
            // the stash, whose drawn edge is always pinned there.
            std::erase(g_suppressed, window.get());
        }
    }

    void widgetsDragMotion(PHLWINDOW window, double pushX) {
        if (!window || !g_dragActive || g_dragWindow.lock() != window)
            return;

        const auto MONITOR = window->m_monitor.lock();
        if (g_dragIsWidget) {
            g_dwell = {};
            SSlot* slot = slotForWidget(window.get());
            if (slot && widgetLeavingStash(window, MONITOR, detachDistance(MONITOR, slot->atRight))) {
                const SUsableEdges EDGES = horizontalUsable(MONITOR);
                const CBox DRAWN = drawnBox(window);
                dbg(std::format("widget: detach widget drawnRight={:.1f} usableRight={:.1f} pull={:.1f} need={:.1f}",
                                DRAWN.x + DRAWN.w, MONITOR ? MONITOR->m_position.x + EDGES.right : 0.0,
                                MONITOR ? (MONITOR->m_position.x + EDGES.right) - (DRAWN.x + DRAWN.w) : 0.0,
                                detachDistance(MONITOR, slot->atRight)));
                switchBackDuringDrag(*slot, window, MONITOR);
            }
            return;
        }

        unsuppressIfClear(window, MONITOR);
        evaluateWidgetDwell(window, MONITOR, pushX);
    }

    void widgetsDragEnded() {
        if (!g_dragActive)
            return;

        const auto WINDOW = g_dragWindow.lock();
        g_dragActive   = false;
        g_dragWindow   = {};
        g_dwell        = {};
        const bool WAS_WIDGET = g_dragIsWidget;
        g_dragIsWidget = false;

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
                restoreSlot(*slot);
                std::erase_if(g_slots, [slot](const SSlot& entry) { return &entry == slot; });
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
        if (!g_pending || !window || !window->mapped())
            return;
        if (window.get() == g_pending->originalRaw || window == g_pending->original.lock())
            return;

        // Correlate the launched view by the environment token. This avoids
        // adopting an unrelated window that maps during the launch window.
        const auto ENV = window->getEnv();
        const auto IT  = ENV.find("ULTRABOLIC_WIDGET_TOKEN");
        if (IT == ENV.end() || IT->second != g_pending->token)
            return;

        finishLaunch(*g_pending, window);
    }

    void widgetsWindowDestroyed(Desktop::View::CWindow* window) {
        if (!window)
            return;

        std::erase(g_suppressed, window);

        if (g_pending && g_pending->originalRaw == window) {
            g_pending.reset();
            return;
        }

        if (SSlot* asOriginal = slotForOriginal(window); asOriginal != nullptr) {
            closeWidgetFor(*asOriginal);
            std::erase_if(g_slots, [asOriginal](const SSlot& entry) { return &entry == asOriginal; });
            return;
        }

        if (SSlot* asWidget = slotForWidget(window); asWidget != nullptr) {
            const auto ORIGINAL = asWidget->original.lock();
            const bool hadFocus = Desktop::focusState() && Desktop::focusState()->window() == asWidget->widget.lock();
            if (ORIGINAL && ORIGINAL->mapped()) {
                ORIGINAL->setHidden(false);
                suppress(ORIGINAL.get());
                if (hadFocus)
                    g_restoreFocus = ORIGINAL;
            }
            std::erase_if(g_slots, [asWidget](const SSlot& entry) { return &entry == asWidget; });
        }
    }

    void widgetsTick() {
        if (g_unloading)
            return;

        if (!g_slots.empty() || g_pending)
            ensureSuperviseTimer();

        const bool RULES_CHANGED =
            !g_rulesValid || g_lastRules != g_cfg.widgetRules || g_lastEnabled != g_cfg.widgetEnabled;
        if (RULES_CHANGED) {
            g_rulesValid  = true;
            g_lastEnabled = g_cfg.widgetEnabled;
            g_lastRules   = g_cfg.widgetRules;
            reconcileWidgetRules();
            g_pending.reset();
        }

        if (!g_enabled || !g_cfg.widgetEnabled) {
            if (!g_slots.empty())
                widgetsRestoreAll();
            g_pending.reset();
        }

        if (g_pending && std::chrono::steady_clock::now() > g_pending->deadline)
            g_pending.reset();

        // Motion events stop while the pointer is held still. The dwell is
        // evaluated from the tick so "hold at the edge" can complete without
        // another move.
        if (g_dragActive && !g_dragIsWidget && g_dwell.active) {
            if (const auto WINDOW = g_dragWindow.lock())
                evaluateWidgetDwell(WINDOW, WINDOW->m_monitor.lock(), g_dwell.push);
        }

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

            const bool ORIGINAL_ALIVE = ORIGINAL && ORIGINAL->mapped() && ORIGINAL->isFloating() && !Fullscreen::controller()->isFullscreen(ORIGINAL);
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
                const bool DRAGGING = g_dragActive && g_dragWindow.lock() == WIDGET;
                if (!DRAGGING) {
                    const auto AGE = std::chrono::steady_clock::now() - slot.createdAt;
                    int targetW = slot.baseWidth;
                    int targetH = slot.baseHeight;
                    if (AGE > std::chrono::milliseconds(300)) {
                        if (const auto MIN = WIDGET->minSize()) {
                            targetW = std::max(targetW, static_cast<int>(std::ceil(MIN->x)));
                            targetH = std::max(targetH, static_cast<int>(std::ceil(MIN->y)));
                        }
                    }
                    const Vector2D SIZE = WIDGET->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                    // The client's minimum is a content size; the frame can be a
                    // few pixels larger. A small tolerance prevents a resize
                    // loop while still normalising the initial oversized map.
                    const bool SIZE_MISMATCH = std::abs(SIZE.x - targetW) > 16.0 || std::abs(SIZE.y - targetH) > 16.0;

                    // A client-side resize can keep the centre instead of the
                    // outer edge. Re-pin whenever the real frame no longer sits
                    // on the usable edge, even when the size already matches.
                    bool offEdge = false;
                    if (const auto MONITOR = WIDGET->m_monitor.lock()) {
                        const SUsableEdges EDGES = horizontalUsable(MONITOR);
                        const double EDGE = MONITOR->m_position.x + (slot.atRight ? EDGES.right : EDGES.left);
                        const CBox LAYOUT = WIDGET->layoutBox();
                        const double OUTER = slot.atRight ? LAYOUT.x + LAYOUT.w : LAYOUT.x;
                        offEdge = std::abs(OUTER - EDGE) > 2.0;
                    }

                    if (SIZE_MISMATCH || offEdge) {
                        if (const auto MONITOR = WIDGET->m_monitor.lock()) {
                            const int centreY = static_cast<int>(std::lround(drawnBox(WIDGET).middle().y));
                            pinWidget(WIDGET, MONITOR, slot.atRight, centreY, targetW, targetH);
                            if (g_pHyprRenderer)
                                g_pHyprRenderer->damageWindow(WIDGET);
                        }
                    }
                }
                ++index;
                continue;
            }

            if (ORIGINAL_ALIVE)
                ORIGINAL->setHidden(false);
            closeWidgetFor(slot);
            std::erase_if(g_slots, [&slot](const SSlot& entry) { return &entry == &slot; });
        }

        if (g_slots.empty() && !g_pending)
            stopSuperviseTimer();
    }

    void widgetsRestoreAll() {
        stopSuperviseTimer();
        stopDwellTimer();
        for (SSlot& slot : g_slots)
            restoreSlot(slot);
        g_slots.clear();
        g_pending.reset();
        g_dwell = {};
        g_restoreFocus = {};
        g_suppressed.clear();
    }

} // namespace ultrabolic
