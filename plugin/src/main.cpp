#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <format>

inline HANDLE PHANDLE = nullptr;

static SP<IPC::Socket1::SCommand> g_pStatusCommand;

// Temporary: the plugin's own log, so we can tell "never loaded" from
// "loaded but the command did not register".
static void dbg(const std::string& line) {
    if (FILE* f = fopen("/tmp/ultrabolic-debug.log", "a")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fclose(f);
    }
}

namespace {

    // Layout for the first cut: one-sided, focus band on the left, stash right.
    constexpr double FOCUS_FRACTION = 2.0 / 3.0;
    constexpr double EDGE_SCALE     = 1.0 / 9.0;

    // Exponent over the edge scale. Flat at the horizon (u = 0), unit slope at
    // the screen edge (u = 1), and p(0.5) = 0.5, so the midpoint is exactly the
    // geometric mean sqrt(1/9) = 1/3.
    double exponent(double u) {
        return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u;
    }

    // Scale for a window whose centre sits at x on a monitor of the given width.
    double scaleAt(double x, double width) {
        const double focusEnd = width * FOCUS_FRACTION;
        if (x <= focusEnd || width <= focusEnd)
            return 1.0;
        const double u = std::clamp((x - focusEnd) / (width - focusEnd), 0.0, 1.0);
        return std::pow(EDGE_SCALE, exponent(u));
    }

}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

static std::string statusText() {
    const auto WINDOW  = Desktop::focusState()->window();
    const auto MONITOR = Desktop::focusState()->monitor();

    if (!WINDOW)
        return "ultrabolic: no focused window";
    if (!MONITOR)
        return "ultrabolic: no focused monitor";

    const auto POS = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    const auto SIZ = WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

    // measured relative to the monitor, which is what the field is defined on
    const double LOCAL_X  = POS.x - MONITOR->m_position.x;
    const double CENTRE_X = LOCAL_X + SIZ.x / 2.0;
    const double S        = scaleAt(CENTRE_X, MONITOR->m_size.x);

    return std::format("x={:.0f} w={:.0f} mon={:.0f}x{:.0f} floating={} scale={:.3f}",
                       CENTRE_X, SIZ.x, MONITOR->m_size.x, MONITOR->m_size.y, WINDOW->isFloating(), S);
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    dbg(std::format("init: handle={} api={}", static_cast<void*>(handle), HYPRLAND_API_VERSION));

    // A registered hyprctl command, not a dispatcher: 0.57 routes
    // `hyprctl dispatch` through the Lua config provider, so dispatchers added
    // by plugins are unreachable from a shell.
    g_pStatusCommand = HyprlandAPI::registerHyprCtlCommand(PHANDLE, {
        .name    = "ultrabolic",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = [](const IPC::Socket1::SRequest& req) {
            const auto OUT = statusText();
            dbg(std::format("command: '{}' -> {}", req.command, OUT));
            return IPC::Socket1::SResponse(OUT);
        },
    });

    dbg(std::format("init: command registered = {}", g_pStatusCommand ? "yes" : "no"));

    HyprlandAPI::addNotification(PHANDLE, "[ultrabolic] loaded", CHyprColor(0.5, 0.9, 0.6, 1.0), 3000);

    return {
        .name        = "ultrabolic",
        .description = "Scale field: windows shrink as they leave the focus band",
        .author      = "fezjo",
        .version     = "0.1.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    if (g_pStatusCommand)
        HyprlandAPI::unregisterHyprCtlCommand(PHANDLE, g_pStatusCommand);
}
