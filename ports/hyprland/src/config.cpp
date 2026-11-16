#include "common.hpp"

#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <typeinfo>
#include <unordered_map>

namespace ultrabolic {

    namespace {

        bool g_registered = false;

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

        void addFloat(HANDLE handle, const char* name, const char* description, float def, std::optional<float> min = {},
                      std::optional<float> max = {}) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CFloatValue>(name, description, def,
                                                                                   Config::Values::SFloatValueOptions{.min = min, .max = max});
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
        }

        void addInt(HANDLE handle, const char* name, const char* description, int64_t def, std::optional<int64_t> min = {},
                    std::optional<int64_t> max = {}, std::optional<std::unordered_map<std::string, Config::INTEGER>> map = {}) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CIntValue>(
                name, description, def, Config::Values::SIntValueOptions{.min = min, .max = max, .map = std::move(map)});
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
        }

        void addColor(HANDLE handle, const char* name, const char* description, int64_t def) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CColorValue>(name, description, def);
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
        }

        void addBool(HANDLE handle, const char* name, const char* description, bool def) {
            auto value = Hyprutils::Memory::makeShared<Config::Values::CBoolValue>(name, description, def);
            if (!HyprlandAPI::addConfigValueV2(handle, value))
                dbg(std::format("config: failed to register {}", name));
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

        // Defaults come from a default-constructed config, so SConfig is the
        // only place a default is written down.
        SConfig g_defaults;

        struct SFloatKey {
            const char* name;
            const char* description;
            double& (*          field)(SConfig&);
            float def;
            float min;
            float max;
            // Bands are normalised by their sum, so an individual value above
            // 1 is meaningful. The max still bounds the native Hyprland value.
            bool clampMax = true;
        };

        const SFloatKey FLOAT_KEYS[] = {
            {"plugin:ultrabolic:band_left", "width of the left stash band as a fraction of the monitor (0 disables it)", fBandLeft,
             static_cast<float>(fBandLeft(g_defaults)), 0.0F, 1.0F, false},
            {"plugin:ultrabolic:band_center", "width of the focus band as a fraction of the monitor (0 disables it)", fBandCenter,
             static_cast<float>(fBandCenter(g_defaults)), 0.0F, 1.0F, false},
            {"plugin:ultrabolic:band_right", "width of the right stash band as a fraction of the monitor (0 disables it)", fBandRight,
             static_cast<float>(fBandRight(g_defaults)), 0.0F, 1.0F, false},
            {"plugin:ultrabolic:edge_scale", "scale at the monitor edge", fEdgeScale, static_cast<float>(fEdgeScale(g_defaults)), 0.02F, 1.0F},
            {"plugin:ultrabolic:grid_alpha", "grid line opacity", fGridAlpha, static_cast<float>(fGridAlpha(g_defaults)), 0.0F, 1.0F},
            {"plugin:ultrabolic:grid_thickness", "grid line width in device pixels", fGridThickness, static_cast<float>(fGridThickness(g_defaults)),
             0.1F, 20.0F},
            {"plugin:ultrabolic:highlight_alpha", "drag highlight opacity", fHighlightAlpha, static_cast<float>(fHighlightAlpha(g_defaults)), 0.0F,
             1.0F},
            {"plugin:ultrabolic:highlight_thickness", "drag highlight line width in device pixels", fHighlightThickness,
             static_cast<float>(fHighlightThickness(g_defaults)), 0.1F, 20.0F},
            {"plugin:ultrabolic:widget_edge_threshold", "logical pixels from the usable edge that count as at the edge", fWidgetEdge,
             static_cast<float>(fWidgetEdge(g_defaults)), 0.0F, 512.0F},
            {"plugin:ultrabolic:widget_detach_fraction", "fraction of the stash band a widget must be pulled to restore its window", fWidgetDetach,
             static_cast<float>(fWidgetDetach(g_defaults)), 0.0F, 1.0F},
            {"plugin:ultrabolic:widget_push_fraction", "fraction of the monitor width a window must be pushed past the clamp to become a widget",
             fWidgetPush, static_cast<float>(fWidgetPush(g_defaults)), 0.0F, 1.0F},
        };

        struct SIntKey {
            const char*                                      name;
            const char*                                      description;
            int SConfig::*                                   field;
            int64_t                                          def;
            int64_t                                          min;
            int64_t                                          max;
            std::optional<std::unordered_map<std::string, Config::INTEGER>> map;
        };

        const SIntKey INT_KEYS[] = {
            {"plugin:ultrabolic:grid_mode", "0 = none, 1 = grid, 2 = grid + drag highlight", &SConfig::gridMode, g_defaults.gridMode, 0, 2,
             std::unordered_map<std::string, Config::INTEGER>{{"none", 0}, {"grid", 1}, {"highlight", 2}}},
            {"plugin:ultrabolic:tiled_scope", "tiled windows: 0 = use the whole monitor, 1 = stay inside the focus band", &SConfig::tiledScope,
             g_defaults.tiledScope, 0, 1, std::unordered_map<std::string, Config::INTEGER>{{"full", 0}, {"focus", 1}}},
            {"plugin:ultrabolic:widget_dwell_ms", "milliseconds the edge + minimum scale + push state must hold", &SConfig::widgetDwellMs,
             g_defaults.widgetDwellMs, 0, 5000, std::nullopt},
        };

        struct SColorKey {
            const char*   name;
            const char*   description;
            CHyprColor SConfig::* field;
            int64_t       def;
        };

        const SColorKey COLOR_KEYS[] = {
            {"plugin:ultrabolic:grid_color", "grid line colour (RGB, alpha comes from grid_alpha)", &SConfig::gridColor,
             static_cast<int64_t>(g_defaults.gridColor.getAsHex())},
            {"plugin:ultrabolic:highlight_color", "drag highlight colour (RGB, alpha comes from highlight_alpha)", &SConfig::highlightColor,
             static_cast<int64_t>(g_defaults.highlightColor.getAsHex())},
        };

        struct SBoolKey {
            const char*    name;
            const char*    description;
            bool SConfig::* field;
            bool           def;
        };

        const SBoolKey BOOL_KEYS[] = {
            {"plugin:ultrabolic:widget_enabled", "replace matching dragged windows with widget cards", &SConfig::widgetEnabled,
             g_defaults.widgetEnabled},
        };

    }

    void registerConfig(HANDLE handle) {
        for (const auto& key : FLOAT_KEYS)
            addFloat(handle, key.name, key.description, key.def, key.min, key.max);
        for (const auto& key : INT_KEYS)
            addInt(handle, key.name, key.description, key.def, key.min, key.max, key.map);
        for (const auto& key : COLOR_KEYS)
            addColor(handle, key.name, key.description, key.def);
        for (const auto& key : BOOL_KEYS)
            addBool(handle, key.name, key.description, key.def);

        g_registered = true;
        refreshConfig();
    }

    void refreshConfig() {
        if (!g_registered)
            return;

        // Precedence: native Hyprland values (when explicitly set) > WM-local
        // ultrabolic.toml > shared ultrabolic/config.toml > built-in defaults.
        SConfig next;
        if (!loadFileConfig(next))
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
            if (const auto V = readNative<bool>(key.name)) {
                next.*key.field = *V;
                nativeSet();
            }
        }

        normaliseConfig(next);

        g_cfg = next;
    }

    void normaliseConfig(SConfig& config) {
        for (const auto& key : FLOAT_KEYS) {
            double& value = key.field(config);
            if (!std::isfinite(value))
                value = static_cast<double>(key.def);
            value = std::max(value, static_cast<double>(key.min));
            if (key.clampMax)
                value = std::min(value, static_cast<double>(key.max));
        }
        for (const auto& key : INT_KEYS)
            config.*key.field = static_cast<int>(std::clamp<int64_t>(config.*key.field, key.min, key.max));
    }

    void unregisterConfig() {
        g_registered = false;
    }

}
