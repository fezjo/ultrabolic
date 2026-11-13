#include "field.h"

#include "config.h"

#include <algorithm>
#include <cmath>

namespace ultrabolic
{

double exponent(double u)
{
    return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u;
}

Bands bandsPx(double width, const Config &config)
{
    const double left = std::max(0.0, config.shape.left);
    const double center = std::max(0.0, config.shape.center);
    const double right = std::max(0.0, config.shape.right);
    const double total = left + center + right;
    if (total <= 1e-9) {
        return {0.0, width, 0.0};
    }
    return {width * left / total, width * center / total, width * right / total};
}

double scaleAt(double x, double width, const Config &config)
{
    const Bands bands = bandsPx(width, config);
    const double edge = std::clamp(config.shape.edge, 0.02, 1.0);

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

double solveFieldScale(double anchorX, double a, double width, const Config &config, double previous, bool preferStash)
{
    const double edge = std::clamp(config.shape.edge, 0.02, 1.0);
    const double low = std::min(1.0, edge);
    const double high = std::max(1.0, edge);
    if (high - low < 1e-9) {
        return 1.0;
    }

    const auto error = [&](double s) {
        return scaleAt(anchorX + a * s, width, config) - s;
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

} // namespace ultrabolic
