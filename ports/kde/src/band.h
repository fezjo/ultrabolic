#pragma once

#include "field.h"

#include <algorithm>
#include <limits>

namespace ultrabolic
{

/**
 * Vertical extent of the highlighted grid rows, in output-local logical
 * coordinates. Rows are `height/2 + k * CELL * sh(x)` for k in
 * `[kc - span, kc + span]` and the field scale `sh` in `[shMin, 1]`. The
 * returned span is clamped to the output and includes the highlight pen width
 * (`thickness`, in device pixels) plus antialiasing room.
 */
struct BandSpan {
    double top = 0.0;
    double bottom = 0.0;
    bool valid = false;
};

inline BandSpan highlightBand(double height, double shMin, int kc, int span,
                              double scale, double thickness)
{
    if (height <= 0.0 || span < 0) {
        return {};
    }
    shMin = std::clamp(shMin, 0.0, 1.0);

    // The row extrema over k and sh are at these four corners.
    const double kMin = double(kc - span);
    const double kMax = double(kc + span);
    double top = std::numeric_limits<double>::infinity();
    double bottom = -std::numeric_limits<double>::infinity();
    for (const double k : {kMin, kMax}) {
        for (const double sh : {shMin, 1.0}) {
            const double y = height / 2.0 + k * CELL * sh;
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
    }

    const double margin = thickness / std::max<double>(scale, 1e-6) + 2.0;
    top = std::max(0.0, top - margin);
    bottom = std::min(height, bottom + margin);
    if (bottom - top < 1.0) {
        return {};
    }
    return {top, bottom, true};
}

} // namespace ultrabolic
