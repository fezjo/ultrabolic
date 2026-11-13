#pragma once

#include <QColor>
#include <QObject>
#include <QString>

class QFileSystemWatcher;

namespace ultrabolic
{

struct Shape {
    double left = 0.0;
    double center = 2.0 / 3.0;
    double right = 1.0 / 3.0;
    double edge = 1.0 / 9.0;

    bool operator==(const Shape &) const = default;
};

struct Config {
    Shape shape;
    int gridMode = 2; // 0 none, 1 grid, 2 grid + highlight
    QColor gridColor = QColor(QStringLiteral("#ffffff"));
    double gridAlpha = 0.105;
    double gridThickness = 2.25; // device pixels
    QColor highlightColor = QColor(QStringLiteral("#ffb454"));
    double highlightAlpha = 0.55;
    double highlightThickness = 2.6; // device pixels
    int tiledScope = 0; // 0 full monitor, 1 focus band only
    bool mipmaps = true;

    bool operator==(const Config &) const = default;
};

/**
 * Reads the shared ultrabolic.toml.
 *
 * Lookup order (first existing file wins):
 *   1. $XDG_CONFIG_HOME/ultrabolic.toml
 *   2. $XDG_CONFIG_HOME/ultrabolic/config.toml
 *
 * The WM-local file replaces the shared file. No file is created automatically;
 * common/config/config.toml is the commented example to copy.
 */
class ConfigLoader : public QObject
{
    Q_OBJECT

public:
    explicit ConfigLoader(QObject *parent = nullptr);
    ~ConfigLoader() override;

    const Config &config() const;
    QString activePath() const;
    bool reload();

Q_SIGNALS:
    void changed();

private:
    QString resolvePath() const;
    void watchPath(const QString &path);

    Config m_config;
    QString m_activePath;
    QFileSystemWatcher *m_watcher = nullptr;
};

} // namespace ultrabolic
