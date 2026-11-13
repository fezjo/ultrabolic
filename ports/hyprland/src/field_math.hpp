#pragma once

#include <algorithm>
#include <cmath>

namespace ultrabolic::math {

    // Field geometry shared by the renderer, pointer mapping and drag solver.
    // Kept free of compositor types so it can be unit tested.
    struct SShape {
        double left   = 0.0;
        double center = 2.0 / 3.0;
        double right  = 1.0 / 3.0;
        double edge   = 1.0 / 9.0;

        bool operator==(const SShape&) const = default;
    };

    struct SBands {
        double left = 0, center = 0, right = 0;
    };

    inline double exponent(double u) {
        return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u;
    }

    inline SBands bands(const SShape& shape, double width) {
        double left   = std::max(0.0, shape.left);
        double right  = std::max(0.0, shape.right);
        double center = std::max(0.0, shape.center);
        double total  = left + center + right;
        if (total <= 1e-9)
            return {0, width, 0};

        return {width * left / total, width * center / total, width * right / total};
    }

    inline double scaleAt(const SShape& shape, double x, double width) {
        const SBands BANDS = bands(shape, width);
        const double EDGE  = std::clamp(shape.edge, 0.02, 1.0);

        if (BANDS.left > 0 && x < BANDS.left) {
            const double U = std::clamp((BANDS.left - x) / BANDS.left, 0.0, 1.0);
            return std::pow(EDGE, exponent(U));
        }

        const double FOCUS_END = BANDS.left + BANDS.center;
        if (BANDS.right > 0 && x > FOCUS_END) {
            const double U = std::clamp((x - FOCUS_END) / BANDS.right, 0.0, 1.0);
            return std::pow(EDGE, exponent(U));
        }

        return 1.0;
    }

    inline double minScale(const SShape& shape, double width) {
        const SBands B = bands(shape, width);
        if (B.left <= 0 && B.right <= 0)
            return 1.0;
        return std::min(1.0, std::clamp(shape.edge, 0.02, 1.0));
    }

    inline double maxScale(const SShape& shape, double width) {
        const SBands B = bands(shape, width);
        if (B.left <= 0 && B.right <= 0)
            return 1.0;
        return std::max(1.0, std::clamp(shape.edge, 0.02, 1.0));
    }

    // Exact equilibrium for a drag whose drawn hotspot is `a` box-units from
    // the centre: centre = anchor + a*s and s = scaleAt(centre). The map can
    // fold, so scan for roots and bisect; return the root nearest `previous`.
    inline double solveDragScale(const SShape& shape, double anchorLocalX, double a, double width, double previous) {
        const double edge = std::clamp(shape.edge, 0.02, 1.0);
        const double low  = std::min(1.0, edge);
        const double high = std::max(1.0, edge);
        if (high - low < 1e-9)
            return 1.0;

        const auto error = [&](double s) { return scaleAt(shape, anchorLocalX + a * s, width) - s; };

        const double start = std::clamp(previous, low, high);
        double       best = start, bestErr = std::abs(error(start));
        double       root = -1.0, rootDistance = 1e9;

        constexpr int SAMPLES = 48;
        double        previousS = low;
        double        previousError = error(low);
        for (int i = 1; i <= SAMPLES; i++) {
            const double s     = low + (high - low) * i / SAMPLES;
            const double value = error(s);
            if (std::abs(value) < bestErr) {
                best    = s;
                bestErr = std::abs(value);
            }

            if ((previousError <= 0 && value >= 0) || (previousError >= 0 && value <= 0)) {
                double left = previousS, right = s, leftError = previousError;
                for (int step = 0; step < 40; step++) {
                    const double middle = (left + right) / 2.0;
                    const double midErr = error(middle);
                    if ((leftError <= 0 && midErr <= 0) || (leftError >= 0 && midErr >= 0)) {
                        left      = middle;
                        leftError = midErr;
                    } else
                        right = middle;
                }
                const double candidate = (left + right) / 2.0;
                const double distance  = std::abs(candidate - start);
                if (distance < rootDistance) {
                    root         = candidate;
                    rootDistance = distance;
                }
            }

            previousS     = s;
            previousError = value;
        }

        return root >= 0 ? root : best;
    }

    // Horizontal clamp: only sides with a non-zero stash band are protected.
    // `posX` is the real window x; returns the clamped real x.
    inline double clampScaledX(const SShape& shape, double posX, double windowWidth, double visualWidth, double monitorX, double monitorWidth) {
        const SBands BANDS = bands(shape, monitorWidth);
        const bool   clampLeft  = BANDS.left > 0.5;
        const bool   clampRight = BANDS.right > 0.5;
        if (!clampLeft && !clampRight)
            return posX;

        const double offsetX = (windowWidth - visualWidth) / 2.0;
        const double minX    = monitorX - offsetX;
        const double maxX    = monitorX + monitorWidth - offsetX - visualWidth;

        if (clampLeft && clampRight)
            return maxX < minX ? (minX + maxX) / 2.0 : std::clamp(posX, minX, maxX);
        if (clampLeft)
            return std::max(posX, minX);
        return std::min(posX, maxX);
    }

}
