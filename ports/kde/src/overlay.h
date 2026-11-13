#pragma once

#include <QSize>
#include <memory>
#include <unordered_map>

class QImage;

namespace KWin
{
class GLTexture;
class LogicalOutput;
}

namespace ultrabolic
{

struct Config;

struct RowSet {
    bool active = false;
    int kc = 0;
    int span = 0;

    bool operator==(const RowSet &) const = default;
};

/**
 * Per-output background layers. The grid and the drag highlight have separate
 * textures: the grid is static while the highlight row set changes during a
 * drag, and a drag must not rebuild the whole grid.
 */
class OverlayCache
{
public:
    OverlayCache();
    ~OverlayCache();

    KWin::GLTexture *gridTextureFor(KWin::LogicalOutput *output, const Config &config, quint64 revision);
    KWin::GLTexture *highlightTextureFor(KWin::LogicalOutput *output, const Config &config, const RowSet &rows, quint64 revision);
    void clear();
    void clearHighlight();
    void removeOutput(KWin::LogicalOutput *output);

private:
    struct Entry;
    std::unordered_map<KWin::LogicalOutput *, std::unique_ptr<Entry>> m_entries;
};

} // namespace ultrabolic
