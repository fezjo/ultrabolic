#pragma once

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/helpers/Color.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include "field_math.hpp"

#include <string>
#include <vector>

class CEventLoopTimer;

namespace ultrabolic {

    // Grid geometry: one cell is CELL logical pixels in the focus band, where
    // the field is 1:1. Rows are sampled at STEP logical pixels.
    constexpr double CELL = 100.0;
    constexpr double STEP = 4.0;

    using SShape = math::SShape;
    using SBands = math::SBands;
    using SUsableEdges = math::SUsableEdges;

    struct SWidgetRule {
        std::string appId;
        std::string title;
        std::string process;
        std::string command;
        int         width  = 0;
        int         height = 0;
    };

    struct SConfig {
        SShape     shape;
        int        gridMode = 2; // 0 none, 1 grid, 2 grid + highlight
        CHyprColor gridColor{1.0F, 1.0F, 1.0F, 1.0F};
        double     gridAlpha     = 0.105;
        double     gridThickness = 2.25; // device px
        CHyprColor highlightColor{1.0F, 180.0F / 255.0F, 84.0F / 255.0F, 1.0F};
        double     highlightAlpha     = 0.55;
        double     highlightThickness = 2.6; // device px
        int        tiledScope         = 0;   // 0 full monitor, 1 focus band only

        // Switch-to-widget (requirements section 12). Opt-in; the rules are
        // ordered and the first match wins.
        bool                     widgetEnabled       = false;
        double                   widgetEdgeThreshold = 24.0; // logical px
        double                   widgetDetachFraction = 0.05; // of the stash band
        double                   widgetPushFraction   = 0.01; // of the monitor width
        int                      widgetDwellMs        = 150;
        std::vector<SWidgetRule> widgetRules;
    };

    extern SConfig g_cfg;
    extern bool    g_enabled;
    extern bool    g_unloading;

    // Active config file (empty when none), and whether native Hyprland
    // values override it.
    extern std::string g_configFile;
    extern bool         g_nativeOverrides;

    SBands  bandsPx(double width);
    double  scaleAt(double x, double width);
    double  minScale();

    // True when tiled_scope=focus actually reserves the stash bands. The focus
    // band must have a non-zero width, otherwise nothing is confined.
    bool reservesStashBands(const SBands& bands);

    // Usable horizontal edges for a monitor (monitor-local logical pixels).
    // Composes static/user reservations and layer-shell exclusive zones, minus
    // the plugin's own tiled_scope stash bands.
    SUsableEdges horizontalUsable(PHLMONITOR monitor);

    // Drawn scale of a window, including a transient drag override and the
    // widget 1:1 policy.
    double visualScale(PHLWINDOW window);
    double windowScale(PHLWINDOW window);
    // True when the field applies to the window at all: floating and not
    // fullscreen.
    bool   fieldCandidate(PHLWINDOW window);
    // The field box as drawn: centre-anchored, scaled by visualScale().
    CBox windowDrawnBox(PHLWINDOW window);
    void   setWindowScaleOverride(PHLWINDOW window, double scale);
    void   clearWindowScaleOverride(PHLWINDOW window);
    void   forgetWindowScaleOverride(Desktop::View::CWindow* window);
    void   clearWindowScaleOverrides();

    void dbg(const std::string& line);
    void stopTimer(SP<CEventLoopTimer>& timer);
    void damageAllMonitors();
    void endDragSession();

    void        registerConfig(HANDLE handle);
    void        refreshConfig();
    void        normaliseConfig(SConfig& config);
    void        unregisterConfig();
    // Raw TOML values; refreshConfig() normalises after native overrides.
    bool loadFileConfig(SConfig& config);
    // True when the active config file changed on disk.
    bool configFileChanged();

    void drawField(Render::CRenderContext& ctx, PHLMONITOR mon);
    void refreshRowHighlights(PHLWINDOW dragged);
    void clearHighlights();
    void clearOverlayCaches();
    void forgetOverlayMonitor(Monitor::CMonitor* mon);

    bool installRenderHook(HANDLE handle);
    // True when tiled-window popups are drawn above floating windows.
    bool tiledPopupsAboveFloating();
    bool installInputHooks(HANDLE handle);
    bool installLayoutHook(HANDLE handle);
    void removeTransformers();
    void clearDragHotspot();

    void applyTiledReservations();
    void dropTiledReservations();
    void forgetLayoutMonitor(Monitor::CMonitor* mon);

    // Switch-to-widget supervision. The drag hooks feed the edge/minimum/push
    // state; the launch fires while the drag is still live once the dwell
    // elapses, and the source drag is ended when the widget takes over.
    void widgetsConfigChanged();
    void widgetsDragBegin(PHLWINDOW window);
    void widgetsDragMotion(PHLWINDOW window, double pushX);
    void widgetsDragEnded();
    void widgetsWindowOpened(PHLWINDOW window);
    void widgetsWindowFocused(PHLWINDOW window);
    void widgetsWindowDestroyed(Desktop::View::CWindow* window);
    void widgetsTick();
    void widgetsRestoreAll();
    void widgetsRaise(PHLWINDOW window);
    bool widgetsIsWidget(PHLWINDOW window);

    // Diagnostic: what the hooked windowAt() decides at a screen point, and
    // the raw window chain behind that decision.
    std::string hitTestReport(double x, double y);

}
