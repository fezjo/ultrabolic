#include "common.hpp"
#include "window_box.hpp"

#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace ultrabolic {

    SConfig g_cfg;
    bool    g_enabled   = false;
    bool    g_unloading = false;

    std::string g_configFile;
    bool        g_nativeOverrides = false;

    SBands bandsPx(double width) {
        return math::bands(g_cfg.shape, width);
    }

    double scaleAt(double x, double width) {
        return math::scaleAt(g_cfg.shape, x, width);
    }

    double minScale(double width) {
        return math::minScale(g_cfg.shape, width);
    }

    bool reservesStashBands(const SBands& bands) {
        return g_cfg.tiledScope == 1 && bands.center > 0.5;
    }

    SUsableEdges horizontalUsable(PHLMONITOR monitor) {
        if (!monitor)
            return {};

        const SBands B = bandsPx(monitor->m_size.x);
        SUsableEdges edges;
        edges.clampLeft  = B.left > 0.5;
        edges.clampRight = B.right > 0.5;

        double leftInset  = std::max(0.0, monitor->m_reservedArea.left());
        double rightInset = std::max(0.0, monitor->m_reservedArea.right());
        if (reservesStashBands(B)) {
            leftInset  = std::max(0.0, leftInset - B.left);
            rightInset = std::max(0.0, rightInset - B.right);
        }

        edges.left  = leftInset;
        edges.right = monitor->m_size.x - rightInset;
        return edges;
    }

    void dbg(const std::string& line) {
        static const bool ENABLED = [] {
            const char* value = std::getenv("ULTRABOLIC_DEBUG");
            return !value || std::strcmp(value, "0") != 0;
        }();
        if (!ENABLED)
            return;

        if (FILE* f = fopen("/tmp/ultrabolic-debug.log", "a")) {
            std::fprintf(f, "%s\n", line.c_str());
            std::fclose(f);
        }
    }

    namespace {
        std::unordered_map<Desktop::View::CWindow*, double> g_scaleOverrides;
    }

    double windowScale(PHLWINDOW window) {
        if (!window)
            return 1.0;

        if (const auto IT = g_scaleOverrides.find(window.get()); IT != g_scaleOverrides.end())
            return IT->second;

        const auto MONITOR = window->m_monitor.lock();
        if (!MONITOR)
            return 1.0;

        const CBox BOX = windowFieldBox(window);
        const auto EDGES = horizontalUsable(MONITOR);
        return math::effectiveScaleAt(g_cfg.shape, BOX.middle().x - MONITOR->m_position.x, MONITOR->m_size.x, BOX.w, EDGES);
    }

    CBox windowDrawnBox(PHLWINDOW window) {
        return scaledFieldBox(windowFieldBox(window), visualScale(window));
    }

    bool fieldCandidate(PHLWINDOW window) {
        return window && window->isFloating() && !Fullscreen::controller()->isFullscreen(window);
    }

    void setWindowScaleOverride(PHLWINDOW window, double scale) {
        if (window)
            g_scaleOverrides[window.get()] = scale;
    }

    void clearWindowScaleOverride(PHLWINDOW window) {
        if (!window)
            return;

        const auto IT = g_scaleOverrides.find(window.get());
        if (IT == g_scaleOverrides.end())
            return;

        // Damage with the override still in place, then with the real scale.
        // The union clears both the stale drawn box and the newly drawn box;
        // otherwise releasing a fast drag can leave the old size on screen
        // until something else damages the window.
        const double OLD = IT->second;
        if (g_pHyprRenderer)
            g_pHyprRenderer->damageWindow(window);
        g_scaleOverrides.erase(IT);
        if (g_pHyprRenderer)
            g_pHyprRenderer->damageWindow(window);
        dbg(std::format("drag end: win={:x} override={:.3f} real={:.3f}", reinterpret_cast<uintptr_t>(window.get()), OLD, windowScale(window)));
    }

    void forgetWindowScaleOverride(Desktop::View::CWindow* window) {
        if (window)
            g_scaleOverrides.erase(window);
    }

    void clearWindowScaleOverrides() {
        g_scaleOverrides.clear();
    }

    void damageAllMonitors() {
        if (!g_pHyprRenderer)
            return;
        for (const auto& m : State::monitorState()->monitors())
            g_pHyprRenderer->damageMonitor(m);
    }

}
