#include "config.h"

#include "logging.h"

#include <toml++/toml.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <string_view>

Q_LOGGING_CATEGORY(lcUltrabolic, "kwin.ultrabolic", QtInfoMsg)

namespace ultrabolic
{

namespace
{

QString configHome()
{
    const QString fromEnv = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (!fromEnv.isEmpty()) {
        return fromEnv;
    }
    return QDir::homePath() + QStringLiteral("/.config");
}

QString sharedPath()
{
    return configHome() + QStringLiteral("/ultrabolic/config.toml");
}

QString localPath()
{
    return configHome() + QStringLiteral("/ultrabolic.toml");
}

std::optional<QColor> parseColour(const std::string &text)
{
    QString value = QString::fromStdString(text).trimmed();
    if (value.startsWith(QLatin1Char('#'))) {
        value.remove(0, 1);
    }
    if (value.size() != 6 && value.size() != 8) {
        return std::nullopt;
    }
    bool ok = false;
    const uint rgb = value.toUInt(&ok, 16);
    if (!ok) {
        return std::nullopt;
    }
    // Opacity comes from the separate *_alpha key. An 8-digit value follows
    // the usual #AARRGGBB convention, but only its RGB part is used.
    if (value.size() == 8) {
        return QColor((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff);
    }
    return QColor((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff);
}

void warnUnknown(const toml::table &table, std::initializer_list<std::string_view> known, std::string_view section)
{
    for (const auto &[key, node] : table) {
        Q_UNUSED(node);
        const std::string_view name = key.str();
        if (std::find(known.begin(), known.end(), name) == known.end()) {
            qCWarning(lcUltrabolic) << "config: unknown key" << QString::fromStdString(std::string(section) + "." + std::string(name));
        }
    }
}

template<typename T>
void assign(const toml::table &table, std::string_view key, T &target)
{
    if (const auto value = table[key].value<T>()) {
        target = *value;
    }
}

void applyField(const toml::table &table, Config &config)
{
    warnUnknown(table, {"band_left", "band_center", "band_right", "edge_scale"}, "field");
    assign(table, "band_left", config.shape.left);
    assign(table, "band_center", config.shape.center);
    assign(table, "band_right", config.shape.right);
    assign(table, "edge_scale", config.shape.edge);
}

void applyGrid(const toml::table &table, Config &config)
{
    warnUnknown(table,
                {"mode", "color", "alpha", "thickness", "highlight_color", "highlight_alpha", "highlight_thickness"},
                "grid");

    if (const auto mode = table["mode"].value<std::string>()) {
        if (*mode == "none") {
            config.gridMode = 0;
        } else if (*mode == "grid") {
            config.gridMode = 1;
        } else if (*mode == "highlight") {
            config.gridMode = 2;
        } else {
            qCWarning(lcUltrabolic) << "config: unknown grid.mode" << QString::fromStdString(*mode);
        }
    }
    if (const auto colour = table["color"].value<std::string>()) {
        if (const auto parsed = parseColour(*colour)) {
            config.gridColor = *parsed;
        } else {
            qCWarning(lcUltrabolic) << "config: invalid grid.color" << QString::fromStdString(*colour);
        }
    }
    if (const auto colour = table["highlight_color"].value<std::string>()) {
        if (const auto parsed = parseColour(*colour)) {
            config.highlightColor = *parsed;
        } else {
            qCWarning(lcUltrabolic) << "config: invalid grid.highlight_color" << QString::fromStdString(*colour);
        }
    }
    assign(table, "alpha", config.gridAlpha);
    assign(table, "thickness", config.gridThickness);
    assign(table, "highlight_alpha", config.highlightAlpha);
    assign(table, "highlight_thickness", config.highlightThickness);
}

void applyQuality(const toml::table &table, Config &config)
{
    warnUnknown(table, {"mipmaps"}, "quality");
    assign(table, "mipmaps", config.mipmaps);
}

void applyLayout(const toml::table &table, Config &config)
{
    warnUnknown(table, {"tiled_scope"}, "layout");
    if (const auto scope = table["tiled_scope"].value<std::string>()) {
        if (*scope == "full") {
            config.tiledScope = 0;
        } else if (*scope == "focus") {
            config.tiledScope = 1;
        } else {
            qCWarning(lcUltrabolic) << "config: unknown layout.tiled_scope" << QString::fromStdString(*scope);
        }
    }
}

bool validRegex(const QString &pattern)
{
    if (pattern.isEmpty()) {
        return true;
    }
    return QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption).isValid();
}

void applyWidgets(const toml::table &table, Config &config)
{
    warnUnknown(table, {"enabled", "edge_threshold", "detach_fraction", "push_fraction", "dwell_ms", "rules"}, "widgets");

    assign(table, "enabled", config.widgetEnabled);
    assign(table, "edge_threshold", config.widgetEdgeThreshold);
    assign(table, "detach_fraction", config.widgetDetachFraction);
    assign(table, "push_fraction", config.widgetPushFraction);
    assign(table, "dwell_ms", config.widgetDwellMs);

    const auto *rules = table["rules"].as_array();
    if (!rules) {
        return;
    }

    config.widgetRules.clear();
    for (const auto &node : *rules) {
        const auto *rule = node.as_table();
        if (!rule) {
            continue;
        }

        warnUnknown(*rule, {"match_app_id", "match_title", "match_process", "widget", "width", "height"}, "widgets.rules");

        WidgetRule parsed;
        if (const auto text = (*rule)["match_app_id"].value<std::string>()) {
            parsed.appId = QString::fromStdString(*text);
        }
        if (const auto text = (*rule)["match_title"].value<std::string>()) {
            parsed.title = QString::fromStdString(*text);
        }
        if (const auto text = (*rule)["match_process"].value<std::string>()) {
            parsed.process = QString::fromStdString(*text);
        }
        if (const auto text = (*rule)["widget"].value<std::string>()) {
            parsed.command = QString::fromStdString(*text);
        }
        if (const auto number = (*rule)["width"].value<int64_t>()) {
            parsed.width = static_cast<int>(*number);
        }
        if (const auto number = (*rule)["height"].value<int64_t>()) {
            parsed.height = static_cast<int>(*number);
        }

        if (!validRegex(parsed.appId) || !validRegex(parsed.title) || !validRegex(parsed.process)) {
            qCWarning(lcUltrabolic) << "config: widgets.rules: invalid regex ignored";
            continue;
        }
        if (parsed.command.isEmpty()) {
            qCWarning(lcUltrabolic) << "config: widgets.rules: entry without a widget command ignored";
            continue;
        }
        config.widgetRules.append(parsed);
    }
}

void clampConfig(Config &config)
{
    const auto finite = [](double value, double fallback) {
        return std::isfinite(value) ? value : fallback;
    };
    config.shape.left = finite(config.shape.left, 0.0);
    config.shape.center = finite(config.shape.center, 2.0 / 3.0);
    config.shape.right = finite(config.shape.right, 1.0 / 3.0);
    config.shape.edge = finite(config.shape.edge, 1.0 / 9.0);
    config.gridAlpha = finite(config.gridAlpha, 0.105);
    config.gridThickness = finite(config.gridThickness, 2.25);
    config.highlightAlpha = finite(config.highlightAlpha, 0.55);
    config.highlightThickness = finite(config.highlightThickness, 2.6);

    config.shape.left = std::max(0.0, config.shape.left);
    config.shape.center = std::max(0.0, config.shape.center);
    config.shape.right = std::max(0.0, config.shape.right);
    config.shape.edge = std::clamp(config.shape.edge, 0.02, 1.0);

    config.gridMode = std::clamp(config.gridMode, 0, 2);
    config.gridAlpha = std::clamp(config.gridAlpha, 0.0, 1.0);
    config.gridThickness = std::clamp(config.gridThickness, 0.1, 20.0);
    config.highlightAlpha = std::clamp(config.highlightAlpha, 0.0, 1.0);
    config.highlightThickness = std::clamp(config.highlightThickness, 0.1, 20.0);
    config.tiledScope = std::clamp(config.tiledScope, 0, 1);

    config.widgetEdgeThreshold = std::isfinite(config.widgetEdgeThreshold) ? std::max(0.0, config.widgetEdgeThreshold) : 24.0;
    config.widgetDetachFraction = std::isfinite(config.widgetDetachFraction) ? std::clamp(config.widgetDetachFraction, 0.0, 1.0) : 0.05;
    config.widgetPushFraction = std::isfinite(config.widgetPushFraction) ? std::clamp(config.widgetPushFraction, 0.0, 1.0) : 0.01;
    config.widgetDwellMs = std::clamp(config.widgetDwellMs, 0, 5000);
    for (WidgetRule &rule : config.widgetRules) {
        if (rule.width < 1) {
            rule.width = 320;
        }
        if (rule.height < 1) {
            rule.height = 200;
        }
    }
}

} // namespace

ConfigLoader::ConfigLoader(QObject *parent)
    : QObject(parent)
    , m_watcher(new QFileSystemWatcher(this))
{
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &ConfigLoader::reload);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, &ConfigLoader::reload);
    reload();
}

ConfigLoader::~ConfigLoader() = default;

const Config &ConfigLoader::config() const
{
    return m_config;
}

QString ConfigLoader::activePath() const
{
    return m_activePath;
}

QString ConfigLoader::resolvePath() const
{
    const QString local = localPath();
    if (QFileInfo(local).isFile()) {
        return local;
    }
    const QString shared = sharedPath();
    if (QFileInfo(shared).isFile()) {
        return shared;
    }
    return {};
}

void ConfigLoader::watchPath(const QString &path)
{
    const QStringList files = m_watcher->files();
    if (!files.isEmpty()) {
        m_watcher->removePaths(files);
    }
    const QStringList dirs = m_watcher->directories();
    if (!dirs.isEmpty()) {
        m_watcher->removePaths(dirs);
    }

    // Watch the active file and its directory, but also both candidate
    // locations so creating a file later is noticed. Watching only the active
    // path means starting without a config (or with the shared file) would miss
    // a newly created local override.
    QStringList paths;
    const auto addFile = [&paths](const QString &file) {
        if (QFileInfo(file).isFile() && !paths.contains(file)) {
            paths.append(file);
        }
    };
    const auto addDir = [&paths](const QString &dir) {
        if (QFileInfo(dir).isDir() && !paths.contains(dir)) {
            paths.append(dir);
        }
    };

    if (!path.isEmpty()) {
        addFile(path);
        addDir(QFileInfo(path).absolutePath());
    }

    const QString local = localPath();
    const QString shared = sharedPath();
    addFile(local);
    addFile(shared);
    addDir(QFileInfo(local).absolutePath());
    addDir(QFileInfo(shared).absolutePath());

    if (!paths.isEmpty()) {
        m_watcher->addPaths(paths);
    }
}

bool ConfigLoader::reload()
{
    const QString path = resolvePath();
    const bool pathChanged = path != m_activePath;
    m_activePath = path;
    watchPath(path);

    Config next;
    if (!path.isEmpty()) {
        try {
            const toml::table table = toml::parse_file(path.toStdString());
            warnUnknown(table, {"field", "grid", "layout", "quality", "widgets", "switch"}, "ultrabolic");
            if (const auto *field = table["field"].as_table()) {
                applyField(*field, next);
            }
            if (const auto *grid = table["grid"].as_table()) {
                applyGrid(*grid, next);
            }
            if (const auto *layout = table["layout"].as_table()) {
                applyLayout(*layout, next);
            }
            if (const auto *quality = table["quality"].as_table()) {
                applyQuality(*quality, next);
            }
            if (const auto *widgets = table["widgets"].as_table()) {
                applyWidgets(*widgets, next);
            }
            clampConfig(next);
        } catch (const toml::parse_error &error) {
            qCWarning(lcUltrabolic) << "config: parse error in" << path << ":" << QString::fromStdString(std::string(error.description()));
            return false;
        } catch (const std::exception &error) {
            qCWarning(lcUltrabolic) << "config: failed to read" << path << ":" << error.what();
            return false;
        }
    } else {
        clampConfig(next);
    }

    const bool different = !(next == m_config);
    m_config = next;
    qCInfo(lcUltrabolic) << "config: active" << (m_activePath.isEmpty() ? QStringLiteral("<defaults>") : m_activePath);
    if (different || pathChanged) {
        Q_EMIT changed();
    }
    return true;
}

} // namespace ultrabolic
