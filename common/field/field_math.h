#pragma once

#include <algorithm>
#include <cmath>

namespace ultrabolic::math
{

// One grid cell is this many logical pixels in the focus band, where the field
// is 1:1.
inline constexpr double CELL = 100.0;

struct Bands {
    double left = 0.0;
    double center = 0.0;
    double right = 0.0;

    bool operator==(const Bands &) const = default;
};

// Horizon ease: p(0) = 0, p(0.5) = 0.5, p(1) = 1, p'(0) = 0, p'(1) = 1.
inline double exponent(double u)
{
    return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u;
}

// Band widths in monitor-local pixels, normalised from the configured
// fractions. If all three fractions are zero, the focus band covers the whole
// monitor. Shape only needs mutable `left`, `center`, `right` and `edge`
// members, so both ports can pass their own config structs.
template<typename Shape>
Bands bandsPx(double width, const Shape &shape)
{
    const double left = std::max(0.0, shape.left);
    const double center = std::max(0.0, shape.center);
    const double right = std::max(0.0, shape.right);
    const double total = left + center + right;
    if (total <= 1e-9) {
        return {0.0, width, 0.0};
    }
    return {width * left / total, width * center / total, width * right / total};
}

// Field scale at monitor-local x.
template<typename Shape>
double scaleAt(double x, double width, const Shape &shape)
{
    const Bands bands = bandsPx(width, shape);
    const double edge = std::clamp(shape.edge, 0.02, 1.0);

    if (bands.left > 0.0 && x < bands.left) {
        const double u = std::clamp((bands.left - x) / bands.left, 0.0, 1.0);
        return std::pow(edge, exponent(u));
    }

    const double focusEnd = bands.left + bands.center;
    if (bands.right > 0.0 && x > focusEnd) {
        const double u = std::clamp((x - focusEnd) / bands.right, 0.0, 1.0);
        return std::pow(edge, exponent(u));
    }

    return 1.0;
}

template<typename Shape>
double minScale(const Shape &shape)
{
    return std::min(1.0, std::clamp(shape.edge, 0.02, 1.0));
}

// Field scale with the outer-edge fit cap. The drawn field box has width
// `fieldWidth` and is centred on `centreX` (both monitor-local). If it would
// cross a clamped usable edge, shrink until that outer edge is pinned to the
// bound. The cap only lowers the scale (never grows a window) and never goes
// below the minimum field scale.
template<typename Shape>
double fitScaleAt(double scale, double centreX, double fieldWidth,
                  double usableLeft, double usableRight,
                  bool clampLeft, bool clampRight, const Shape &shape)
{
    if (fieldWidth > 0.5) {
        if (clampLeft) {
            scale = std::min(scale, 2.0 * (centreX - usableLeft) / fieldWidth);
        }
        if (clampRight) {
            scale = std::min(scale, 2.0 * (usableRight - centreX) / fieldWidth);
        }
    }
    return std::clamp(scale, minScale(shape), 1.0);
}

// Exact equilibrium scale for a hotspot grab: centre = anchorX + a*s and
// s = scaleAt(centre). The map can fold, so bracket every root and bisect;
// pick the root nearest `previous` to keep the branch continuous.
template<typename Shape>
double solveFieldScale(double anchorX, double a, double width, const Shape &shape,
                       double previous, bool preferStash)
{
    const double edge = std::clamp(shape.edge, 0.02, 1.0);
    const double low = std::min(1.0, edge);
    const double high = std::max(1.0, edge);
    if (high - low < 1e-9) {
        return 1.0;
    }

    const auto error = [&](double s) {
        return scaleAt(anchorX + a * s, width, shape) - s;
    };

    const double start = std::clamp(previous, low, high);
    double best = start;
    double bestError = std::abs(error(start));
    double root = -1.0;
    double rootDistance = 1e9;

    constexpr int samples = 48;
    double previousS = low;
    double previousError = error(low);
    for (int i = 1; i <= samples; ++i) {
        const double s = low + (high - low) * i / samples;
        const double value = error(s);
        if (std::abs(value) < bestError) {
            best = s;
            bestError = std::abs(value);
        }

        if ((previousError <= 0.0 && value >= 0.0) || (previousError >= 0.0 && value <= 0.0)) {
            double candidate = -1.0;
            if (previousError == 0.0) {
                candidate = previousS;
            } else if (value == 0.0) {
                candidate = s;
            } else {
                double left = previousS;
                double right = s;
                double leftError = previousError;
                for (int step = 0; step < 60; ++step) {
                    const double middle = (left + right) / 2.0;
                    const double midError = error(middle);
                    if (midError == 0.0) {
                        left = middle;
                        right = middle;
                        break;
                    }
                    // Compare strict signs. Using <= / >= here would treat an
                    // endpoint that is exactly on the root as belonging to the
                    // opposite side and bisect past the root.
                    if ((leftError < 0.0) == (midError < 0.0)) {
                        left = middle;
                        leftError = midError;
                    } else {
                        right = middle;
                    }
                }
                candidate = (left + right) / 2.0;
            }

            const bool sideMatches = preferStash ? (candidate < 0.999) : (candidate > 0.999);
            const double distance = std::abs(candidate - start) + (sideMatches ? 0.0 : 1000.0);
            if (distance < rootDistance) {
                root = candidate;
                rootDistance = distance;
            }
        }

        previousS = s;
        previousError = value;
    }

    return root >= 0.0 ? root : best;
}

} // namespace ultrabolic::math
