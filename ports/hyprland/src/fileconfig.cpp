#include "common.hpp"

#include <hyprland/src/config/ConfigManager.hpp>

#include <toml++/toml.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <regex>
#include <string_view>

namespace ultrabolic {

    namespace {

        std::filesystem::path xdgConfigHome() {
            if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
                return xdg;
            if (const char* home = std::getenv("HOME"); home && *home)
                return std::filesystem::path(home) / ".config";
            return {};
        }

        std::filesystem::path wmConfigDir() {
            if (Config::mgr()) {
                const std::string MAIN = Config::mgr()->getMainConfigPath();
                if (!MAIN.empty()) {
                    const auto DIR = std::filesystem::path(MAIN).parent_path();
                    if (!DIR.empty())
                        return DIR;
                }
            }

            const auto XDG = xdgConfigHome();
            return XDG.empty() ? std::filesystem::path{} : XDG / "hypr";
        }

        std::string resolveConfigPath() {
            std::error_code error;

            const auto LOCAL = wmConfigDir() / "ultrabolic.toml";
            if (std::filesystem::is_regular_file(LOCAL, error))
                return LOCAL.string();

            const auto XDG = xdgConfigHome();
            if (!XDG.empty()) {
                const auto SHARED = XDG / "ultrabolic" / "config.toml";
                if (std::filesystem::is_regular_file(SHARED, error))
                    return SHARED.string();
            }

            return {};
        }

        std::optional<CHyprColor> parseColour(const std::string& text) {
            if (text.size() < 2 || text.front() != '#')
                return {};
            const std::string HEX = text.substr(1);
            if (HEX.size() != 6 && HEX.size() != 8)
                return {};

            char*      end = nullptr;
            const auto VALUE = std::strtoull(HEX.c_str(), &end, 16);
            if (!end || *end != '\0')
                return {};

            return CHyprColor(HEX.size() == 6 ? (0xFF000000ULL | VALUE) : VALUE);
        }

        void warnUnknown(const toml::table& table, std::initializer_list<std::string_view> known, std::string_view section) {
            for (const auto& [key, node] : table) {
                const std::string_view NAME = key.str();
                if (std::ranges::find(known, NAME) == known.end())
                    dbg(std::format("config: unknown key {}.{}", section, NAME));
            }
        }

        template <typename T>
        void assign(const toml::table& table, std::string_view key, T& target) {
            if (const auto VALUE = table[key].value<T>())
                target = *VALUE;
        }

        void applyField(const toml::table& table, SConfig& config) {
            warnUnknown(table, {"band_left", "band_center", "band_right", "edge_scale"}, "field");

            assign(table, "band_left", config.shape.left);
            assign(table, "band_center", config.shape.center);
            assign(table, "band_right", config.shape.right);
            assign(table, "edge_scale", config.shape.edge);
        }

        void applyGrid(const toml::table& table, SConfig& config) {
            warnUnknown(table, {"mode", "color", "alpha", "thickness", "highlight_color", "highlight_alpha", "highlight_thickness"}, "grid");

            if (const auto MODE = table["mode"].value<std::string>()) {
                if (*MODE == "none")
                    config.gridMode = 0;
                else if (*MODE == "grid")
                    config.gridMode = 1;
                else if (*MODE == "highlight")
                    config.gridMode = 2;
                else
                    dbg(std::format("config: unknown grid.mode '{}'", *MODE));
            }

            if (const auto COLOUR = table["color"].value<std::string>()) {
                if (const auto PARSED = parseColour(*COLOUR))
                    config.gridColor = *PARSED;
                else
                    dbg(std::format("config: invalid grid.color '{}'", *COLOUR));
            }
            if (const auto COLOUR = table["highlight_color"].value<std::string>()) {
                if (const auto PARSED = parseColour(*COLOUR))
                    config.highlightColor = *PARSED;
                else
                    dbg(std::format("config: invalid grid.highlight_color '{}'", *COLOUR));
            }

            assign(table, "alpha", config.gridAlpha);
            assign(table, "thickness", config.gridThickness);
            assign(table, "highlight_alpha", config.highlightAlpha);
            assign(table, "highlight_thickness", config.highlightThickness);
        }

        void applyLayout(const toml::table& table, SConfig& config) {
            warnUnknown(table, {"tiled_scope"}, "layout");

            if (const auto SCOPE = table["tiled_scope"].value<std::string>()) {
                if (*SCOPE == "full")
                    config.tiledScope = 0;
                else if (*SCOPE == "focus")
                    config.tiledScope = 1;
                else
                    dbg(std::format("config: unknown layout.tiled_scope '{}'", *SCOPE));
            }
        }

        bool validRegexes(const SWidgetRule& rule) {
            for (const std::string* pattern : {&rule.appId, &rule.title, &rule.process}) {
                if (pattern->empty())
                    continue;
                try {
                    const std::regex test(*pattern, std::regex::icase);
                } catch (const std::regex_error&) {
                    return false;
                }
            }
            return true;
        }

        void readWidgetRules(const toml::table& widgets, SConfig& config) {
            const toml::array* rules = widgets["rules"].as_array();
            if (!rules)
                return;

            config.widgetRules.clear();
            for (const auto& node : *rules) {
                const toml::table* rule = node.as_table();
                if (!rule)
                    continue;

                warnUnknown(*rule, {"match_app_id", "match_title", "match_process", "widget", "width", "height"}, "widgets.rules");

                SWidgetRule parsed;
                assign(*rule, "match_app_id", parsed.appId);
                assign(*rule, "match_title", parsed.title);
                assign(*rule, "match_process", parsed.process);
                assign(*rule, "widget", parsed.command);
                assign(*rule, "width", parsed.width);
                assign(*rule, "height", parsed.height);

                if (!validRegexes(parsed)) {
                    dbg("config: widgets.rules: invalid regex ignored");
                    continue;
                }
                if (parsed.command.empty()) {
                    dbg("config: widgets.rules: entry without a widget command ignored");
                    continue;
                }
                config.widgetRules.push_back(std::move(parsed));
            }
        }

        void applyWidgets(const toml::table& table, SConfig& config) {
            warnUnknown(table, {"enabled", "edge_threshold", "detach_fraction", "push_fraction", "dwell_ms", "rules"}, "widgets");

            assign(table, "enabled", config.widgetEnabled);
            assign(table, "edge_threshold", config.widgetEdgeThreshold);
            assign(table, "detach_fraction", config.widgetDetachFraction);
            assign(table, "push_fraction", config.widgetPushFraction);
            assign(table, "dwell_ms", config.widgetDwellMs);
            readWidgetRules(table, config);
        }

        void clamp(SConfig& config) {
            config.shape.left   = std::max(0.0, config.shape.left);
            config.shape.center = std::max(0.0, config.shape.center);
            config.shape.right  = std::max(0.0, config.shape.right);
            config.shape.edge   = std::clamp(config.shape.edge, 0.02, 1.0);

            config.gridMode          = std::clamp(config.gridMode, 0, 2);
            config.gridAlpha         = std::clamp(config.gridAlpha, 0.0, 1.0);
            config.gridThickness     = std::clamp(config.gridThickness, 0.1, 20.0);
            config.highlightAlpha    = std::clamp(config.highlightAlpha, 0.0, 1.0);
            config.highlightThickness = std::clamp(config.highlightThickness, 0.1, 20.0);
            config.tiledScope        = std::clamp(config.tiledScope, 0, 1);

            config.widgetEdgeThreshold  = std::max(0.0, config.widgetEdgeThreshold);
            config.widgetDetachFraction = std::clamp(config.widgetDetachFraction, 0.0, 1.0);
            config.widgetPushFraction   = std::clamp(config.widgetPushFraction, 0.0, 1.0);
            config.widgetDwellMs        = std::clamp(config.widgetDwellMs, 0, 5000);
            for (SWidgetRule& rule : config.widgetRules) {
                if (rule.width < 1)
                    rule.width = 320;
                if (rule.height < 1)
                    rule.height = 200;
            }
        }

    }

    namespace {
        struct SConfigWatch {
            std::string                          path;
            std::filesystem::file_time_type      mtime{};
            std::uintmax_t                       size = 0;
            bool                                 valid = false;
        };

        SConfigWatch g_watch;

        void rememberConfigFile(const std::string& path) {
            g_watch = {.path = path};
            if (path.empty()) {
                g_watch.valid = true;
                return;
            }

            std::error_code error;
            g_watch.mtime = std::filesystem::last_write_time(path, error);
            g_watch.size  = std::filesystem::file_size(path, error);
            g_watch.valid = !error;
        }
    }

    bool configFileChanged() {
        static auto LAST = std::chrono::steady_clock::time_point{};
        const auto  NOW  = std::chrono::steady_clock::now();
        if (NOW - LAST < std::chrono::milliseconds(500))
            return false;
        LAST = NOW;

        const std::string PATH = resolveConfigPath();
        if (!g_watch.valid) {
            rememberConfigFile(PATH);
            return false;
        }

        if (PATH != g_watch.path) {
            rememberConfigFile(PATH);
            return true;
        }
        if (PATH.empty())
            return false;

        std::error_code error;
        const auto      MTIME = std::filesystem::last_write_time(PATH, error);
        const auto      SIZE  = std::filesystem::file_size(PATH, error);
        if (error)
            return false;
        if (MTIME == g_watch.mtime && SIZE == g_watch.size)
            return false;

        rememberConfigFile(PATH);
        return true;
    }

    // A WM-local file replaces the shared one; there is no merge. The file is
    // optional and never created automatically. A malformed file leaves the
    // caller's values untouched.
    EFileConfig loadFileConfig(SConfig& config) {
        const std::string PATH = resolveConfigPath();
        rememberConfigFile(PATH);
        if (PATH.empty()) {
            g_configFile.clear();
            return EFileConfig::None;
        }

        g_configFile = PATH;

        try {
            const toml::table TABLE = toml::parse_file(PATH);

            warnUnknown(TABLE, {"field", "grid", "layout", "widgets", "switch"}, "ultrabolic");

            SConfig next;

            if (const auto* FIELD = TABLE["field"].as_table())
                applyField(*FIELD, next);
            if (const auto* GRID = TABLE["grid"].as_table())
                applyGrid(*GRID, next);
            if (const auto* LAYOUT = TABLE["layout"].as_table())
                applyLayout(*LAYOUT, next);
            if (const auto* WIDGETS = TABLE["widgets"].as_table())
                applyWidgets(*WIDGETS, next);

            clamp(next);
            config = next;
            return EFileConfig::Loaded;
        } catch (const toml::parse_error& error) {
            dbg(std::format("config: parse error in {}: {}", PATH, error.description()));
        } catch (const std::exception& error) {
            dbg(std::format("config: failed to read {}: {}", PATH, error.what()));
        }

        return EFileConfig::Error;
    }

}
