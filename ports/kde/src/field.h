#pragma once

namespace ultrabolic
{

struct Config;

// Grid geometry: one cell is CELL logical pixels in the focus band, where the
// field is 1:1. Rows are sampled at STEP logical pixels.
inline constexpr double CELL = 100.0;
inline constexpr double STEP = 4.0;

struct Bands {
    double left = 0.0;
    double center = 0.0;
    double right = 0.0;

    bool operator==(const Bands &) const = default;
};

// Horizon ease: p(0) = 0, p(0.5) = 0.5, p(1) = 1, p'(0) = 0, p'(1) = 1.
double exponent(double u);

// Band widths in monitor-local pixels, normalised from the configured
// fractions. If all three fractions are zero, the focus band covers the whole
// monitor.
Bands bandsPx(double width, const Config &config);

// Field scale at monitor-local x.
double scaleAt(double x, double width, const Config &config);

// Exact equilibrium scale for a hotspot grab: centre = anchorX + a*s and
// s = scaleAt(centre). The map can fold, so bracket every root and bisect;
// pick the root nearest `previous` to keep the branch continuous.
double solveFieldScale(double anchorX, double a, double width, const Config &config, double previous, bool preferStash);

} // namespace ultrabolic
