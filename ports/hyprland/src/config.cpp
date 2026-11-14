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
#include <vector>

namespace ultrabolic {

    namespace {

        std::vector<SP<Config::Values::IValue>> g_registered;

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

        double& fBandLeft(SConfig& config) {
            return config.shape.left;
        }
        double& fBandCenter(SConfig& config) {
            return config.shape.center;
        }
        double& fBandRight(SConfig& config) {
            return config.shape.right;
        }
        double& fEdgeScale(SConfig& config) {
            return config.shape.edge;
        }
        double& fGridAlpha(SConfig& config) {
            return config.gridAlpha;
        }
        double& fGridThickness(SConfig& config) {
            return config.gridThickness;
        }
        double& fHighlightAlpha(SConfig& config) {
            return config.highlightAlpha;
        }
        double& fHighlightThickness(SConfig& config) {
            return config.highlightThickness;
        }
        double& fWidgetEdge(SConfig& config) {
            return config.widgetEdgeThreshold;
        }
        double& fWidgetDetach(SConfig& config) {
            return config.widgetDetachFraction;
        }
        double& fWidgetPush(SConfig& config) {
            return config.widgetPushFraction;
        }

        struct SFloatKey {
            const char* name;
            const char* description;
            double& (*          field)(SConfig&);
            float def;
            float min;
            float max;
        };

        const SFloatKey FLOAT_KEYS[] = {
            {"plugin:ultrabolic:band_left", "width of the left stash band as a fraction of the monitor (0 disables it)", fBandLeft, 0.0F, 0.0F, 1.0F},
            {"plugin:ultrabolic:band_center", "width of the focus band as a fraction of the monitor (0 disables it)", fBandCenter, 2.0F / 3.0F, 0.0F, 1.0F},
            {"plugin:ultrabolic:band_right", "width of the right stash band as a fraction of the monitor (0 disables it)", fBandRight, 1.0F / 3.0F, 0.0F, 1.0F},
            {"plugin:ultrabolic:edge_scale", "scale at the monitor edge", fEdgeScale, 1.0F / 9.0F, 0.02F, 1.0F},
            {"plugin:ultrabolic:grid_alpha", "grid line opacity", fGridAlpha, 0.105F, 0.0F, 1.0F},
            {"plugin:ultrabolic:grid_thickness", "grid line width in device pixels", fGridThickness, 2.25F, 0.1F, 20.0F},
            {"plugin:ultrabolic:highlight_alpha", "drag highlight opacity", fHighlightAlpha, 0.55F, 0.0F, 1.0F},
            {"plugin:ultrabolic:highlight_thickness", "drag highlight line width in device pixels", fHighlightThickness, 2.6F, 0.1F, 20.0F},
            {"plugin:ultrabolic:widget_edge_threshold", "logical pixels from the usable edge that count as at the edge", fWidgetEdge, 24.0F, 0.0F, 512.0F},
            {"plugin:ultrabolic:widget_detach_fraction", "fraction of the stash band a widget must be pulled to restore its window", fWidgetDetach, 0.05F, 0.0F,
             1.0F},
            {"plugin:ultrabolic:widget_push_fraction", "fraction of the monitor width a window must be pushed past the clamp to become a widget",
             fWidgetPush, 0.01F, 0.0F, 1.0F},
        };

        struct SIntKey {
            const char*                                      name;
            const char*                                      description;
            int SConfig::*                                   field;
            int64_t                                          def;
            std::optional<int64_t>                           min;
            std::optional<int64_t>                           max;
            std::optional<std::unordered_map<std::string, Config::INTEGER>> map;
        };

        const SIntKey INT_KEYS[] = {
            {"plugin:ultrabolic:grid_mode", "0 = none, 1 = grid, 2 = grid + drag highlight", &SConfig::gridMode, 2, 0, 2,
             std::unordered_map<std::string, Config::INTEGER>{{"none", 0}, {"grid", 1}, {"highlight", 2}}},
            {"plugin:ultrabolic:tiled_scope", "tiled windows: 0 = use the whole monitor, 1 = stay inside the focus band", &SConfig::tiledScope, 0, 0, 1,
             std::unordered_map<std::string, Config::INTEGER>{{"full", 0}, {"focus", 1}}},
            {"plugin:ultrabolic:widget_dwell_ms", "milliseconds the edge + minimum scale + push state must hold", &SConfig::widgetDwellMs, 150, 0, 5000, std::nullopt},
        };

        struct SColorKey {
            const char*   name;
            const char*   description;
            CHyprColor SConfig::* field;
            int64_t       def;
        };

        const SColorKey COLOR_KEYS[] = {
            {"plugin:ultrabolic:grid_color", "grid line colour (RGB, alpha comes from grid_alpha)", &SConfig::gridColor, 0xFFFFFFFFLL},
            {"plugin:ultrabolic:highlight_color", "drag highlight colour (RGB, alpha comes from highlight_alpha)", &SConfig::highlightColor, 0xFFFFB454LL},
        };

        struct SBoolKey {
            const char*    name;
            const char*    description;
            bool SConfig::* field;
            bool           def;
        };

        const SBoolKey BOOL_KEYS[] = {
            {"plugin:ultrabolic:widget_enabled", "replace matching dragged windows with widget cards", &SConfig::widgetEnabled, false},
        };

    }

    void registerConfig(HANDLE handle) {
        g_registered.clear();

        for (const auto& key : FLOAT_KEYS)
            g_registered.push_back(addFloat(handle, key.name, key.description, key.def, key.min, key.max));
        for (const auto& key : INT_KEYS)
            g_registered.push_back(addInt(handle, key.name, key.description, key.def, key.min, key.max, key.map));
        for (const auto& key : COLOR_KEYS)
            g_registered.push_back(addColor(handle, key.name, key.description, key.def));
        for (const auto& key : BOOL_KEYS)
            g_registered.push_back(addInt(handle, key.name, key.description, key.def ? 1 : 0, 0, 1));

        refreshConfig();
    }

    void refreshConfig() {
        if (g_registered.empty())
            return;

        // Precedence: native Hyprland values (when explicitly set) > WM-local
        // ultrabolic.toml > shared ultrabolic/config.toml > built-in defaults.
        SConfig    next;
        const auto FILE = loadFileConfig(next);
        if (FILE == EFileConfig::Error)
            next = g_cfg;

        g_nativeOverrides = false;
        const auto nativeSet = [&] { g_nativeOverrides = true; };

        for (const auto& key : FLOAT_KEYS) {
            if (const auto V = readNative<float>(key.name)) {
                key.field(next) = static_cast<double>(*V);
                nativeSet();
            }
        }
        for (const auto& key : INT_KEYS) {
            if (const auto V = readNative<int64_t>(key.name)) {
                next.*key.field = static_cast<int>(*V);
                nativeSet();
            }
        }
        for (const auto& key : COLOR_KEYS) {
            if (const auto V = readNative<int64_t>(key.name)) {
                next.*key.field = CHyprColor(static_cast<uint64_t>(*V));
                nativeSet();
            }
        }
        for (const auto& key : BOOL_KEYS) {
            if (const auto V = readNative<int64_t>(key.name)) {
                next.*key.field = *V != 0;
                nativeSet();
            }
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

        g_cfg = next;
    }

    void resetConfig() {
        g_registered.clear();
    }

}
