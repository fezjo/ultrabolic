#pragma once

#include <field/field_math.h>

namespace ultrabolic
{

struct Config;

// The pure field math lives in common/field/field_math.h so other ports can
// use the same curve, band normalisation and drag solver.
using math::CELL;
using math::Bands;
using math::exponent;
using math::fitScaleAt;
using math::minScale;

// Band widths in monitor-local pixels, normalised from the configured
// fractions. If all three fractions are zero, the focus band covers the whole
// monitor.
Bands bandsPx(double width, const Config &config);

// Field scale at monitor-local x.
double scaleAt(double x, double width, const Config &config);

// Exact equilibrium scale for a hotspot grab: centre = anchorX + a*s and
// s = scaleAt(centre). The map can fold, so bracket every root and bisect;
// pick the root nearest `previous` to keep the branch continuous.
double solveFieldScale(double anchorX, double a, double width, const Config &config,
                       double previous, bool preferStash);

} // namespace ultrabolic
