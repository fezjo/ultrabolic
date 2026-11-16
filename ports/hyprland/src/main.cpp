#include "common.hpp"
#include "profile.hpp"
#include "window_box.hpp"

#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>

#include <chrono>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>

inline HANDLE PHANDLE = nullptr;

static SP<IPC::Socket1::SCommand> g_statusCommand;

namespace ultrabolic {

    void stopTimer(SP<CEventLoopTimer>& timer) {
        if (!timer)
            return;
        timer->cancel();
        if (g_pEventLoopManager)
            g_pEventLoopManager->removeTimer(timer);
        timer.reset();
    }

    namespace {

        CHyprSignalListener g_renderListener;
        CHyprSignalListener g_configListener;
        CHyprSignalListener g_propsListener;
        CHyprSignalListener g_dragEndListener;
        CHyprSignalListener g_monitorListener;
        CHyprSignalListener g_focusListener;
        CHyprSignalListener g_windowOpenListener;
        CHyprSignalListener g_windowDestroyListener;
        PHLWINDOWREF        g_lastFocus;
        SP<CEventLoopTimer> g_configPoll;

        void reloadAll();

        void stopConfigPoll() {
            stopTimer(g_configPoll);
        }

        void startConfigPoll() {
            if (g_configPoll)
                return;
            if (!g_pEventLoopManager) {
                dbg("config: event loop unavailable, file watch disabled");
                return;
            }

            g_configPoll = Hyprutils::Memory::makeShared<CEventLoopTimer>(
                std::chrono::milliseconds(500),
                [](SP<CEventLoopTimer> self, void*) {
                    if (ultrabolic::g_unloading)
                        return;
                    if (ultrabolic::configFileChanged())
                        reloadAll();
                    self->updateTimeout(std::chrono::milliseconds(500));
                },
                nullptr);
            g_pEventLoopManager->addTimer(g_configPoll);
        }

        PHLWINDOW resolveTarget(const std::string& argument) {
            const auto ADDRESS = argument.find("0x");
            if (ADDRESS == std::string::npos)
                return Desktop::focusState()->window();

            std::string token = argument.substr(ADDRESS);
            if (const auto END = token.find_first_of(" \t"); END != std::string::npos)
                token.resize(END);

            for (const auto& window : Desktop::windowState()->windows()) {
                if (window && std::format("0x{:x}", reinterpret_cast<uintptr_t>(window.get())) == token)
                    return window;
            }
            return nullptr;
        }

        std::string describeConfig() {
            const std::string SOURCE = (g_configFile.empty() ? "defaults" : g_configFile) + (g_nativeOverrides ? "+native" : "");
            return std::format("bands={:.3f}/{:.3f}/{:.3f} edge={:.3f} grid={} tiled={} config={}", g_cfg.shape.left, g_cfg.shape.center, g_cfg.shape.right,
                               g_cfg.shape.edge, g_cfg.gridMode, g_cfg.tiledScope == 1 ? "focus" : "full", SOURCE);
        }

        std::string statusText(const std::string& argument) {
            const auto WINDOW = resolveTarget(argument);
            if (!WINDOW)
                return "ultrabolic: no such window";

            const auto MONITOR = WINDOW->m_monitor.lock();
            if (!MONITOR)
                return "ultrabolic: window has no monitor";

            const CBox     BOX = windowFieldBox(WINDOW);
            const Vector2D POS = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const Vector2D SIZ = WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const double   CX  = BOX.middle().x - MONITOR->m_position.x;

            return std::format("enabled={} x={:.0f} size={:.0f}x{:.0f} mon={:.0f} floating={} field={:.3f} curve={:.3f} {}", g_enabled, CX, SIZ.x, SIZ.y, MONITOR->m_size.x,
                               WINDOW->isFloating(), visualScale(WINDOW), scaleAt(CX, MONITOR->m_size.x), describeConfig());
        }

        void reloadAll() {
            refreshConfig();
            clearHighlights();
            damageAllMonitors();
            applyTiledReservations();
            ultrabolic::widgetsConfigChanged();
        }

        std::string_view word(std::string_view text) {
            return text.substr(0, text.find_first_of(" \t"));
        }

        std::string_view trimLeft(std::string_view text) {
            while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
                text.remove_prefix(1);
            return text;
        }

    }

}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    ultrabolic::g_enabled   = false;
    ultrabolic::g_unloading = false;
    ultrabolic::g_configFile.clear();

    ultrabolic::registerConfig(PHANDLE);
    ultrabolic::startConfigPoll();

    g_statusCommand = HyprlandAPI::registerHyprCtlCommand(PHANDLE, {
                                                                      .name    = "ultrabolic",
                                                                      .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
                                                                      .handler =
            [](const IPC::Socket1::SRequest& request) {
                std::string out;
                const std::string_view COMMAND = request.command;

                if (ultrabolic::word(COMMAND) != "ultrabolic") {
                    out = "ultrabolic: unknown command";
                } else {
                    std::string_view arguments = ultrabolic::trimLeft(COMMAND.substr(std::string_view("ultrabolic").size()));

                    const auto ACTION = ultrabolic::word(arguments);

                    if (ACTION == "on") {
                        ultrabolic::g_enabled = true;
                        ultrabolic::applyTiledReservations();
                        ultrabolic::damageAllMonitors();
                        out = "ultrabolic: enabled";
                    } else if (ACTION == "off") {
                        ultrabolic::g_enabled = false;
                        ultrabolic::widgetsRestoreAll();
                        ultrabolic::clearHighlights();
                        ultrabolic::clearDragHotspot();
                        ultrabolic::dropTiledReservations();
                        ultrabolic::damageAllMonitors();
                        out = "ultrabolic: disabled";
                    } else if (ACTION == "damage") {
                        ultrabolic::damageAllMonitors();
                        out = "ultrabolic: damaged";
                    } else if (ACTION == "hittest") {
                        double px = 0, py = 0;
                        if (std::sscanf(std::string(arguments).c_str(), "hittest %lf %lf", &px, &py) != 2)
                            out = "ultrabolic: usage: ultrabolic hittest <x> <y>";
                        else
                            out = ultrabolic::hitTestReport(px, py);
                    } else if (ACTION == "reload") {
                        ultrabolic::reloadAll();
                        out = std::format("ultrabolic: {}", ultrabolic::describeConfig());
                    } else if (ACTION == "profile") {
                        const std::string_view REST = ultrabolic::trimLeft(arguments.substr(ACTION.size()));
                        if (!REST.empty() && ultrabolic::word(REST) != "reset") {
                            out = "ultrabolic: usage: ultrabolic profile [reset]";
                        } else {
                            if (!REST.empty())
                                ultrabolic::profileReset();
                            out = ultrabolic::profileReport();
                        }
                    } else if (ACTION == "config") {
                        if (ultrabolic::configFileChanged())
                            ultrabolic::reloadAll();
                        out = std::format("ultrabolic: {}", ultrabolic::describeConfig());
                    } else if (ACTION.empty() || ACTION.starts_with("0x")) {
                        if (ultrabolic::configFileChanged())
                            ultrabolic::reloadAll();
                        out = ultrabolic::statusText(request.command);
                    } else {
                        out = "ultrabolic: unknown command";
                    }
                }

                ultrabolic::dbg(std::format("command '{}' -> {}", request.command, out));
                return IPC::Socket1::SResponse(out);
            },
                                                                  });

    ultrabolic::g_renderListener = Event::bus()->m_events.render.stage.listen([](Event::SRenderStageEvent event) {
        if (ultrabolic::g_unloading || event.stage != RENDER_POST_WALLPAPER || !event.monitor || !event.context)
            return;
        if (event.context->get().m_renderingSnapshot)
            return;
        ultrabolic::profileFrame();
        ultrabolic::drawField(event.context->get(), event.monitor);
    });

    ultrabolic::g_configListener = Event::bus()->m_events.config.reloaded.listen([] { ultrabolic::reloadAll(); });

    ultrabolic::g_propsListener = Event::bus()->m_events.config.props_refreshed.listen([](bool) { ultrabolic::reloadAll(); });

    ultrabolic::g_focusListener = Event::bus()->m_events.window.active.listen([](PHLWINDOW window, Desktop::eFocusReason) {
        if (ultrabolic::g_unloading)
            return;
        ultrabolic::widgetsWindowFocused(window);
        if (!ultrabolic::g_enabled) {
            ultrabolic::g_lastFocus = window;
            return;
        }
        if (!g_pHyprRenderer)
            return;
        const auto OLD = ultrabolic::g_lastFocus.lock();
        ultrabolic::g_lastFocus = window;
        // Focus changes repaint borders; the transformer can otherwise leave
        // half of the old/new drawn border stale.
        if (OLD)
            g_pHyprRenderer->damageWindow(OLD, true);
        if (window)
            g_pHyprRenderer->damageWindow(window, true);
    });

    ultrabolic::g_monitorListener = Event::bus()->m_events.monitor.destroyMon.listen([](PHLMONITOR monitor) {
        ultrabolic::forgetOverlayMonitor(monitor.get());
        ultrabolic::forgetLayoutMonitor(monitor.get());
    });

    ultrabolic::g_windowOpenListener = Event::bus()->m_events.window.open.listen([](PHLWINDOW window) {
        if (!ultrabolic::g_unloading)
            ultrabolic::widgetsWindowOpened(window);
    });

    ultrabolic::g_windowDestroyListener = Event::bus()->m_events.window.destroy.listen([](PHLWINDOWREF window) {
        ultrabolic::forgetWindowScaleOverride(window.get());
        if (!ultrabolic::g_unloading)
            ultrabolic::widgetsWindowDestroyed(window.get());
    });

    if (g_layoutManager && g_layoutManager->dragController())
        ultrabolic::g_dragEndListener = g_layoutManager->dragController()->m_events.ended.listen([] {
            ultrabolic::endDragSession();
        });

    const bool RENDER_HOOK = ultrabolic::installRenderHook(PHANDLE);
    const bool INPUT_HOOK  = ultrabolic::installInputHooks(PHANDLE);
    const bool LAYOUT_HOOK = ultrabolic::installLayoutHook(PHANDLE);

    if (!RENDER_HOOK || !INPUT_HOOK || !LAYOUT_HOOK)
        HyprlandAPI::addNotification(PHANDLE, "[ultrabolic] hook install incomplete, see /tmp/ultrabolic-debug.log", CHyprColor(0.95, 0.35, 0.3, 1.0), 8000);

    ultrabolic::dbg(std::format("init: build {} {} render={} input={} layout={} {}", __DATE__, __TIME__, RENDER_HOOK ? "yes" : "no", INPUT_HOOK ? "yes" : "no",
                                LAYOUT_HOOK ? "yes" : "no", ultrabolic::describeConfig()));

    HyprlandAPI::addNotification(PHANDLE, "[ultrabolic] loaded", CHyprColor(0.5, 0.9, 0.6, 1.0), 3000);

    return {
        .name        = "ultrabolic",
        .description = "Scale field: windows shrink as they leave the focus band",
        .author      = "fezjo",
        .version     = "0.4.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    ultrabolic::g_enabled   = false;
    ultrabolic::g_unloading = true;

    ultrabolic::stopConfigPoll();
    ultrabolic::g_renderListener.reset();
    ultrabolic::g_configListener.reset();
    ultrabolic::g_propsListener.reset();
    ultrabolic::g_dragEndListener.reset();
    ultrabolic::g_monitorListener.reset();
    ultrabolic::g_focusListener.reset();
    ultrabolic::g_windowOpenListener.reset();
    ultrabolic::g_windowDestroyListener.reset();

    ultrabolic::widgetsRestoreAll();
    ultrabolic::clearHighlights();
    ultrabolic::clearDragHotspot();
    ultrabolic::clearWindowScaleOverrides();
    ultrabolic::removeTransformers();
    ultrabolic::dropTiledReservations();
    ultrabolic::clearOverlayCaches();
    ultrabolic::damageAllMonitors();
    ultrabolic::unregisterConfig();

    if (g_statusCommand)
        HyprlandAPI::unregisterHyprCtlCommand(PHANDLE, g_statusCommand);
}
