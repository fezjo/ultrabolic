#include "overlay.h"

#include "config.h"
#include "field.h"

#include <core/output.h>
#include <opengl/gltexture.h>

#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace ultrabolic
{

namespace
{

struct Layer
{
    std::unique_ptr<KWin::GLTexture> texture;
    QSize size;
    qreal scale = 0.0;
    quint64 revision = 0;
    RowSet rows;
    double bandTop = 0.0;
    double bandHeight = 0.0;
    bool valid = false;
};

struct Geometry
{
    std::vector<double> sh;
    std::vector<double> aAt;
    int columns = 0;
    qreal width = 0;
    qreal height = 0;
    double smin = 1.0;
};

Geometry fieldGeometry(const KWin::Rect &rect, qreal scale, const Config &config)
{
    Geometry geometry;
    geometry.width = rect.width();
    geometry.height = rect.height();
    geometry.columns = std::max(1, qCeil(geometry.width));

    geometry.sh.resize(geometry.columns + 1);
    for (int x = 0; x <= geometry.columns; ++x) {
        geometry.sh[x] = scaleAt(std::min<double>(x, geometry.width), geometry.width, config);
        geometry.smin = std::min(geometry.smin, geometry.sh[x]);
    }

    geometry.aAt.assign(geometry.columns + 1, 0.0);
    for (int x = 0; x < geometry.columns; ++x) {
        geometry.aAt[x + 1] = geometry.aAt[x] + 1.0 / std::max(geometry.sh[x], 1e-9);
    }

    const Bands bands = bandsPx(geometry.width, config);
    const double focusCenter = bands.left + bands.center / 2.0;
    const double a0 = geometry.aAt[std::clamp(qRound(focusCenter), 0, geometry.columns)];
    for (double &value : geometry.aAt) {
        value -= a0;
    }

    Q_UNUSED(scale);
    return geometry;
}

void drawGrid(QPainter &painter, const Geometry &geometry, const Config &config, qreal scale)
{
    QColor grid = config.gridColor;
    grid.setAlphaF(config.gridAlpha);
    QPen gridPen(grid, std::max(0.1, config.gridThickness / scale), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(gridPen);

    const auto solveX = [&](double target) {
        if (target < geometry.aAt.front() || target > geometry.aAt.back()) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        int lo = 0;
        int hi = geometry.columns;
        while (hi - lo > 1) {
            const int mid = (lo + hi) / 2;
            if (geometry.aAt[mid] < target) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        const double span = geometry.aAt[hi] - geometry.aAt[lo];
        return span > 0.0 ? lo + (target - geometry.aAt[lo]) / span : double(lo);
    };

    // Verticals are level sets of A(x) = integral dx / s(x).
    for (int k = qCeil(geometry.aAt.front() / CELL); k * CELL <= geometry.aAt.back(); ++k) {
        const double x = solveX(k * CELL);
        if (!std::isfinite(x)) {
            continue;
        }
        painter.drawLine(QPointF(x, 0.0), QPointF(x, geometry.height));
    }

    // Rows are constant logical Y, with pixel spacing scaled by the local field.
    const int maxK = qCeil((geometry.height / 2.0) / (CELL * std::max(geometry.smin, 1e-3)));
    for (int k = -maxK; k <= maxK; ++k) {
        QPolygonF row;
        for (int x = 0; x <= geometry.columns; x += 4) {
            row.append(QPointF(x, geometry.height / 2.0 + k * CELL * geometry.sh[x]));
        }
        if (!row.isEmpty() && row.constLast().x() < geometry.width) {
            row.append(QPointF(geometry.width, geometry.height / 2.0 + k * CELL * geometry.sh[geometry.columns]));
        }
        painter.drawPolyline(row);
    }
}

void drawHighlight(QPainter &painter, const Geometry &geometry, const Config &config, const RowSet &rows, qreal scale)
{
    if (!rows.active) {
        return;
    }

    QColor highlight = config.highlightColor;
    highlight.setAlphaF(config.highlightAlpha);
    QPen highlightPen(highlight, std::max(0.1, config.highlightThickness / scale), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(highlightPen);

    for (int k = rows.kc - rows.span; k <= rows.kc + rows.span; ++k) {
        QPolygonF row;
        for (int x = 0; x <= geometry.columns; x += 4) {
            row.append(QPointF(x, geometry.height / 2.0 + k * CELL * geometry.sh[x]));
        }
        if (!row.isEmpty() && row.constLast().x() < geometry.width) {
            row.append(QPointF(geometry.width, geometry.height / 2.0 + k * CELL * geometry.sh[geometry.columns]));
        }
        painter.drawPolyline(row);
    }
}

struct Band
{
    double top = 0.0;
    double bottom = 0.0;
    bool valid = false;
};

Band highlightBand(const Geometry &geometry, const RowSet &rows, qreal scale, const Config &config)
{
    if (!rows.active) {
        return {};
    }

    const double kMin = rows.kc - rows.span;
    const double kMax = rows.kc + rows.span;
    double top = std::numeric_limits<double>::infinity();
    double bottom = -std::numeric_limits<double>::infinity();
    // Row y is height/2 + k * CELL * sh(x), so the extrema over the row range
    // and the field range are at these four corners.
    for (const double k : {kMin, kMax}) {
        for (const double sh : {geometry.smin, 1.0}) {
            const double y = geometry.height / 2.0 + k * CELL * sh;
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
    }

    // The highlight pen width is in device pixels; convert it to logical and
    // leave room for antialiasing.
    const double margin = config.highlightThickness / std::max<double>(scale, 1e-6) + 2.0;
    top = std::max(0.0, top - margin);
    bottom = std::min<double>(geometry.height, bottom + margin);
    if (bottom - top < 1.0) {
        return {};
    }
    return {top, bottom, true};
}

std::unique_ptr<KWin::GLTexture> buildTexture(const KWin::Rect &rect,
                                              qreal scale,
                                              const Config &config,
                                              const RowSet &rows,
                                              bool grid,
                                              bool highlight,
                                              double bandTop = 0.0,
                                              double bandBottom = -1.0)
{
    const double logicalTop = bandTop;
    const double logicalBottom = bandBottom > bandTop ? bandBottom : rect.height();
    const QSize deviceSize(qRound(rect.width() * scale),
                           qRound((logicalBottom - logicalTop) * scale));
    if (deviceSize.isEmpty()) {
        return nullptr;
    }

    QImage image(deviceSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const Geometry geometry = fieldGeometry(rect, scale, config);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.scale(scale, scale);
    painter.translate(0.0, -logicalTop);

    if (grid) {
        drawGrid(painter, geometry, config, scale);
    }
    if (highlight && config.gridMode >= 2) {
        drawHighlight(painter, geometry, config, rows, scale);
    }

    painter.end();
    return KWin::GLTexture::upload(image);
}

} // namespace

struct OverlayCache::Entry
{
    Layer grid;
    Layer highlight;
};

OverlayCache::OverlayCache() = default;
OverlayCache::~OverlayCache() = default;

void OverlayCache::clear()
{
    m_entries.clear();
}

void OverlayCache::clearHighlight()
{
    for (auto &[output, entry] : m_entries) {
        Q_UNUSED(output);
        entry->highlight = Layer{};
    }
}

void OverlayCache::removeOutput(KWin::LogicalOutput *output)
{
    m_entries.erase(output);
}

KWin::GLTexture *OverlayCache::gridTextureFor(KWin::LogicalOutput *output, const Config &config, quint64 revision)
{
    if (!output || config.gridMode <= 0) {
        return nullptr;
    }

    const KWin::Rect rect = output->geometry();
    const qreal scale = output->scale();
    const QSize size(qRound(rect.width() * scale), qRound(rect.height() * scale));
    if (size.isEmpty()) {
        return nullptr;
    }

    std::unique_ptr<Entry> &slot = m_entries[output];
    if (!slot) {
        slot = std::make_unique<Entry>();
    }
    Layer &layer = slot->grid;
    if (layer.valid && layer.size == size && qFuzzyCompare(layer.scale + 1.0, scale + 1.0) && layer.revision == revision) {
        return layer.texture.get();
    }

    layer.texture = buildTexture(rect, scale, config, RowSet{}, true, false);
    layer.size = size;
    layer.scale = scale;
    layer.revision = revision;
    layer.valid = true;
    return layer.texture.get();
}

HighlightTexture OverlayCache::highlightTextureFor(KWin::LogicalOutput *output, const Config &config, const RowSet &rows, quint64 revision)
{
    if (!output || config.gridMode < 2 || !rows.active) {
        return {};
    }

    const KWin::Rect rect = output->geometry();
    const qreal scale = output->scale();
    const QSize size(qRound(rect.width() * scale), qRound(rect.height() * scale));
    if (size.isEmpty()) {
        return {};
    }

    std::unique_ptr<Entry> &slot = m_entries[output];
    if (!slot) {
        slot = std::make_unique<Entry>();
    }
    Layer &layer = slot->highlight;
    if (layer.valid
        && layer.size == size
        && qFuzzyCompare(layer.scale + 1.0, scale + 1.0)
        && layer.revision == revision
        && layer.rows == rows) {
        return {layer.texture.get(), layer.bandTop, layer.bandHeight};
    }

    const Geometry geometry = fieldGeometry(rect, scale, config);
    const Band band = highlightBand(geometry, rows, scale, config);
    if (!band.valid) {
        layer.texture.reset();
        layer.valid = false;
        return {};
    }

    layer.texture = buildTexture(rect, scale, config, rows, false, true, band.top, band.bottom);
    layer.size = size;
    layer.scale = scale;
    layer.revision = revision;
    layer.rows = rows;
    layer.bandTop = band.top;
    layer.bandHeight = band.bottom - band.top;
    layer.valid = true;
    return {layer.texture.get(), layer.bandTop, layer.bandHeight};
}

} // namespace ultrabolic
