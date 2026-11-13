#include "common.hpp"

#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <typeinfo>
#include <unordered_map>

namespace ultrabolic {

    namespace {

        SP<Config::Values::CFloatValue> BAND_LEFT;
        SP<Config::Values::CFloatValue> BAND_CENTER;
        SP<Config::Values::CFloatValue> BAND_RIGHT;
        SP<Config::Values::CFloatValue> EDGE_SCALE;

        SP<Config::Values::CIntValue> GRID_MODE;
        SP<Config::Values::CIntValue> TILED_SCOPE;

        SP<Config::Values::CFloatValue> WIDGET_EDGE_THRESHOLD;
        SP<Config::Values::CFloatValue> WIDGET_DETACH_FRACTION;
        SP<Config::Values::CFloatValue> WIDGET_PUSH_FRACTION;
        SP<Config::Values::CIntValue>   WIDGET_DWELL_MS;

        SP<Config::Values::CColorValue> GRID_COLOR;
        SP<Config::Values::CFloatValue> GRID_ALPHA;
        SP<Config::Values::CFloatValue> GRID_THICKNESS;

        SP<Config::Values::CColorValue> HIGHLIGHT_COLOR;
        SP<Config::Values::CFloatValue> HIGHLIGHT_ALPHA;
        SP<Config::Values::CFloatValue> HIGHLIGHT_THICKNESS;

        // Values are read through the config manager rather than the IValue
        // object: with a Lua config the manager keeps its own value storage.
        // Only values explicitly set by the user override the file.
        template <typename T>
        std::optional<T> readNative(const char* name) {
            if (!Config::mgr())
                return {};

            const auto REPLY = Config::mgr()->getConfigValue(name);
            if (!REPLY.dataptr || !REPLY.type || *REPLY.type != typeid(T))
                return {};
            if (!REPLY.setByUser || !*REPLY.setByUser)
                return {};

            const auto VALUE = *reinterpret_cast<const T* const*>(REPLY.dataptr);
            if (!VALUE)
                return {};
            return *VALUE;
        }

        SP<Config::Values::CFloatValue> addFloat(HANDLE handle, const char* name, const char* description, float def, std::optional<float> min = {},
                                                 std::optional<float> max = {}) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CFloatValue>(name, description, def,
                                                                                   Config::Values::SFloatValueOptions{.min = min, .max = max});
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
            return value;
        }

        SP<Config::Values::CIntValue> addInt(HANDLE handle, const char* name, const char* description, int64_t def, std::optional<int64_t> min = {},
                                             std::optional<int64_t> max = {}, std::optional<std::unordered_map<std::string, Config::INTEGER>> map = {}) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CIntValue>(
                name, description, def, Config::Values::SIntValueOptions{.min = min, .max = max, .map = std::move(map)});
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
            return value;
        }

        SP<Config::Values::CColorValue> addColor(HANDLE handle, const char* name, const char* description, int64_t def) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CColorValue>(name, description, def);
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
            return value;
        }

    }

    void registerConfig(HANDLE handle) {
        BAND_LEFT = addFloat(handle, "plugin:ultrabolic:band_left", "width of the left stash band as a fraction of the monitor (0 disables it)", 0.0F, 0.0F, 1.0F);
        BAND_CENTER =
            addFloat(handle, "plugin:ultrabolic:band_center", "width of the focus band as a fraction of the monitor (0 disables it)", 2.0F / 3.0F, 0.0F, 1.0F);
        BAND_RIGHT = addFloat(handle, "plugin:ultrabolic:band_right", "width of the right stash band as a fraction of the monitor (0 disables it)", 1.0F / 3.0F, 0.0F, 1.0F);
        EDGE_SCALE = addFloat(handle, "plugin:ultrabolic:edge_scale", "scale at the monitor edge", 1.0F / 9.0F, 0.02F, 1.0F);

        GRID_MODE = addInt(handle, "plugin:ultrabolic:grid_mode", "0 = none, 1 = grid, 2 = grid + drag highlight", 2, 0, 2,
                           std::unordered_map<std::string, Config::INTEGER>{{"none", 0}, {"grid", 1}, {"highlight", 2}});

        GRID_COLOR     = addColor(handle, "plugin:ultrabolic:grid_color", "grid line colour (RGB, alpha comes from grid_alpha)", 0xFFFFFFFFLL);
        GRID_ALPHA     = addFloat(handle, "plugin:ultrabolic:grid_alpha", "grid line opacity", 0.105F, 0.0F, 1.0F);
        GRID_THICKNESS = addFloat(handle, "plugin:ultrabolic:grid_thickness", "grid line width in device pixels", 2.25F, 0.1F, 20.0F);

        HIGHLIGHT_COLOR = addColor(handle, "plugin:ultrabolic:highlight_color", "drag highlight colour (RGB, alpha comes from highlight_alpha)", 0xFFFFB454LL);
        HIGHLIGHT_ALPHA = addFloat(handle, "plugin:ultrabolic:highlight_alpha", "drag highlight opacity", 0.55F, 0.0F, 1.0F);
        HIGHLIGHT_THICKNESS =
            addFloat(handle, "plugin:ultrabolic:highlight_thickness", "drag highlight line width in device pixels", 2.6F, 0.1F, 20.0F);

        TILED_SCOPE = addInt(handle, "plugin:ultrabolic:tiled_scope", "tiled windows: 0 = use the whole monitor, 1 = stay inside the focus band", 0, 0, 1,
                             std::unordered_map<std::string, Config::INTEGER>{{"full", 0}, {"focus", 1}});

        WIDGET_EDGE_THRESHOLD =
            addFloat(handle, "plugin:ultrabolic:widget_edge_threshold", "logical pixels from the usable edge that count as at the edge", 24.0F, 0.0F, 512.0F);
        WIDGET_DETACH_FRACTION =
            addFloat(handle, "plugin:ultrabolic:widget_detach_fraction", "fraction of the stash band a widget must be pulled to restore its window", 0.05F, 0.0F, 1.0F);
        WIDGET_PUSH_FRACTION =
            addFloat(handle, "plugin:ultrabolic:widget_push_fraction", "fraction of the monitor width a window must be pushed past the clamp to become a widget",
                     0.01F, 0.0F, 1.0F);
        WIDGET_DWELL_MS =
            addInt(handle, "plugin:ultrabolic:widget_dwell_ms", "milliseconds the edge + minimum scale + push state must hold", 150, 0, 5000);

        refreshConfig();
    }

    void refreshConfig() {
        if (!BAND_LEFT)
            return;

        // Precedence: native Hyprland values (when explicitly set) > WM-local
        // ultrabolic.toml > shared ultrabolic/config.toml > built-in defaults.
        SConfig    next;
        const auto FILE = loadFileConfig(next);
        if (FILE == EFileConfig::Error)
            next = g_cfg;

        g_nativeOverrides = false;
        const auto nativeSet = [&] { g_nativeOverrides = true; };

        if (const auto V = readNative<float>("plugin:ultrabolic:band_left")) {
            next.shape.left = std::max(0.0, static_cast<double>(*V));
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:band_center")) {
            next.shape.center = std::max(0.0, static_cast<double>(*V));
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:band_right")) {
            next.shape.right = std::max(0.0, static_cast<double>(*V));
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:edge_scale")) {
            next.shape.edge = static_cast<double>(*V);
            nativeSet();
        }

        if (const auto V = readNative<int64_t>("plugin:ultrabolic:grid_mode")) {
            next.gridMode = static_cast<int>(*V);
            nativeSet();
        }

        if (const auto V = readNative<int64_t>("plugin:ultrabolic:grid_color")) {
            next.gridColor = CHyprColor(static_cast<uint64_t>(*V));
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:grid_alpha")) {
            next.gridAlpha = static_cast<double>(*V);
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:grid_thickness")) {
            next.gridThickness = static_cast<double>(*V);
            nativeSet();
        }

        if (const auto V = readNative<int64_t>("plugin:ultrabolic:highlight_color")) {
            next.highlightColor = CHyprColor(static_cast<uint64_t>(*V));
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:highlight_alpha")) {
            next.highlightAlpha = static_cast<double>(*V);
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:highlight_thickness")) {
            next.highlightThickness = static_cast<double>(*V);
            nativeSet();
        }
        if (const auto V = readNative<int64_t>("plugin:ultrabolic:tiled_scope")) {
            next.tiledScope = static_cast<int>(*V);
            nativeSet();
        }

        if (const auto V = readNative<float>("plugin:ultrabolic:widget_edge_threshold")) {
            next.widgetEdgeThreshold = static_cast<double>(*V);
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:widget_detach_fraction")) {
            next.widgetDetachFraction = static_cast<double>(*V);
            nativeSet();
        }
        if (const auto V = readNative<float>("plugin:ultrabolic:widget_push_fraction")) {
            next.widgetPushFraction = static_cast<double>(*V);
            nativeSet();
        }
        if (const auto V = readNative<int64_t>("plugin:ultrabolic:widget_dwell_ms")) {
            next.widgetDwellMs = static_cast<int>(*V);
            nativeSet();
        }

        next.shape.left   = std::max(0.0, next.shape.left);
        next.shape.center = std::max(0.0, next.shape.center);
        next.shape.right  = std::max(0.0, next.shape.right);
        next.shape.edge   = std::clamp(next.shape.edge, 0.02, 1.0);
        next.gridMode     = std::clamp(next.gridMode, 0, 2);
        next.gridAlpha    = std::clamp(next.gridAlpha, 0.0, 1.0);
        next.gridThickness = std::clamp(next.gridThickness, 0.1, 20.0);
        next.highlightAlpha = std::clamp(next.highlightAlpha, 0.0, 1.0);
        next.highlightThickness = std::clamp(next.highlightThickness, 0.1, 20.0);
        next.tiledScope = std::clamp(next.tiledScope, 0, 1);
        next.widgetEdgeThreshold  = std::max(0.0, next.widgetEdgeThreshold);
        next.widgetDetachFraction = std::clamp(next.widgetDetachFraction, 0.0, 1.0);
        next.widgetPushFraction   = std::clamp(next.widgetPushFraction, 0.0, 1.0);
        next.widgetDwellMs        = std::clamp(next.widgetDwellMs, 0, 5000);

        // The colour alpha fields are descriptive; the renderer uses the
        // separate alpha knobs.
        next.gridColor.a      = next.gridAlpha;
        next.highlightColor.a = next.highlightAlpha;

        g_cfg = next;
    }

    void resetConfig() {
        BAND_LEFT.reset();
        BAND_CENTER.reset();
        BAND_RIGHT.reset();
        EDGE_SCALE.reset();
        GRID_MODE.reset();
        TILED_SCOPE.reset();
        GRID_COLOR.reset();
        GRID_ALPHA.reset();
        GRID_THICKNESS.reset();
        HIGHLIGHT_COLOR.reset();
        HIGHLIGHT_ALPHA.reset();
        HIGHLIGHT_THICKNESS.reset();
        WIDGET_EDGE_THRESHOLD.reset();
        WIDGET_DETACH_FRACTION.reset();
        WIDGET_PUSH_FRACTION.reset();
        WIDGET_DWELL_MS.reset();
    }

}
