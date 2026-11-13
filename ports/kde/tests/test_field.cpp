// Unit tests for the shared field math. These run without KWin: the same
// scaleAt()/bandsPx()/solveFieldScale() functions used by the renderer, input
// mapping and clamp are exercised directly.
#include "config.h"
#include "field.h"

#include <cmath>
#include <cstdio>

using namespace ultrabolic;

namespace
{

int g_failures = 0;

void check(bool condition, const char *expression, int line)
{
    if (!condition) {
        std::fprintf(stderr, "test_field.cpp:%d: check failed: %s\n", line, expression);
        ++g_failures;
    }
}

bool near(double a, double b, double epsilon = 1e-9)
{
    return std::abs(a - b) <= epsilon;
}

} // namespace

#define CHECK(expression) check((expression), #expression, __LINE__)

int main()
{
    // The ease function anchors from the requirements.
    CHECK(near(exponent(0.0), 0.0));
    CHECK(near(exponent(0.5), 0.5));
    CHECK(near(exponent(1.0), 1.0));

    const Config config; // defaults: one-sided band, edge = 1/9
    constexpr double width = 1200.0;

    const Bands bands = bandsPx(width, config);
    CHECK(near(bands.left, 0.0));
    CHECK(near(bands.center, 800.0));
    CHECK(near(bands.right, 400.0));

    // Full focus band.
    CHECK(near(scaleAt(0.0, width, config), 1.0));
    CHECK(near(scaleAt(bands.left + bands.center, width, config), 1.0));
    CHECK(near(scaleAt(width / 2.0, width, config), 1.0));

    // Requirement anchors in the stash: u = 0.5 -> 1/3, u = 1 -> 1/9.
    CHECK(near(scaleAt(width, width, config), config.shape.edge, 1e-12));
    CHECK(near(scaleAt(1000.0, width, config), 1.0 / 3.0, 1e-6));

    // The field decreases monotonically across the stash.
    double previous = 1.0;
    for (int x = 800; x <= 1200; x += 10) {
        const double scale = scaleAt(x, width, config);
        CHECK(scale <= previous + 1e-12);
        CHECK(scale >= config.shape.edge - 1e-12);
        previous = scale;
    }

    // A zero band lets the focus band cover the whole monitor.
    Config open;
    open.shape.left = 0.0;
    open.shape.center = 0.0;
    open.shape.right = 0.0;
    const Bands openBands = bandsPx(width, open);
    CHECK(near(openBands.left, 0.0));
    CHECK(near(openBands.center, width));
    CHECK(near(openBands.right, 0.0));
    CHECK(near(scaleAt(0.0, width, open), 1.0));
    CHECK(near(scaleAt(width, width, open), 1.0));

    // Fractions are normalised, not clamped individually.
    Config weighted;
    weighted.shape.left = 1.0;
    weighted.shape.center = 2.0;
    weighted.shape.right = 3.0;
    const Bands weightedBands = bandsPx(width, weighted);
    CHECK(near(weightedBands.left, 200.0));
    CHECK(near(weightedBands.center, 400.0));
    CHECK(near(weightedBands.right, 600.0));

    // With an on-centre grab (a = 0) the equilibrium is exactly the field
    // scale at the anchor, so the solver must reproduce it.
    for (const double anchor : {850.0, 950.0, 1000.0, 1100.0, 1190.0}) {
        const double expected = scaleAt(anchor, width, config);
        const double solved = solveFieldScale(anchor, 0.0, width, config, 0.5, true);
        if (!near(solved, expected, 1e-6)) {
            std::fprintf(stderr, "anchor %.1f: expected %.9f solved %.9f\n", anchor, expected, solved);
        }
        CHECK(near(solved, expected, 1e-6));
    }

    // Off-centre grabs must return a scale inside the field range and satisfy
    // the equilibrium equation when a root exists.
    for (const double anchor : {950.0, 1000.0, 1100.0}) {
        for (const double a : {-80.0, -40.0, 40.0, 80.0}) {
            const double solved = solveFieldScale(anchor, a, width, config, 0.5, true);
            CHECK(solved >= config.shape.edge - 1e-9);
            CHECK(solved <= 1.0 + 1e-9);
            const double residual = std::abs(scaleAt(anchor + a * solved, width, config) - solved);
            // A shallow grab near the horizon can have no exact root; only
            // require convergence for the deep-stash cases.
            if (anchor >= 1000.0) {
                CHECK(residual < 1e-5);
            }
        }
    }

    // Every band layout covers the output exactly once.
    for (const Config *candidate : {static_cast<const Config *>(&config), static_cast<const Config *>(&open), static_cast<const Config *>(&weighted)}) {
        const Bands b = bandsPx(width, *candidate);
        CHECK(near(b.left + b.center + b.right, width, 1e-9));
        // The focus band is exactly 1:1.
        CHECK(near(scaleAt(b.left, width, *candidate), 1.0));
        CHECK(near(scaleAt(b.left + b.center, width, *candidate), 1.0));
    }

    // An equal two-sided field is mirror-symmetric.
    Config mirrored;
    mirrored.shape.left = 0.5;
    mirrored.shape.center = 0.0;
    mirrored.shape.right = 0.5;
    for (int x = 0; x <= 1200; x += 25) {
        CHECK(near(scaleAt(x, width, mirrored), scaleAt(width - x, width, mirrored), 1e-9));
    }

    // The edge scale is clamped into the usable range.
    Config extreme;
    extreme.shape.edge = 5.0;
    CHECK(near(scaleAt(width, width, extreme), 1.0));
    extreme.shape.edge = 0.0;
    CHECK(near(scaleAt(width, width, extreme), 0.02));

    // The solver must be idempotent: feeding back its own result selects the
    // same branch. This catches discontinuities at the horizon and at roots
    // that land exactly on a sample.
    for (double anchor = 0.0; anchor <= width; anchor += 37.0) {
        for (double a = -260.0; a <= 260.0; a += 65.0) {
            for (const double previous : {0.15, 0.4, 0.7, 0.95}) {
                const double solved = solveFieldScale(anchor, a, width, config, previous, true);
                CHECK(std::isfinite(solved));
                CHECK(solved >= config.shape.edge - 1e-9);
                CHECK(solved <= 1.0 + 1e-9);
                const double again = solveFieldScale(anchor, a, width, config, solved, true);
                if (!near(again, solved, 1e-9)) {
                    std::fprintf(stderr,
                                 "not idempotent anchor=%.1f a=%.1f previous=%.3f solved=%.9f again=%.9f\n",
                                 anchor, a, previous, solved, again);
                }
                CHECK(near(again, solved, 1e-9));
            }
        }
    }

    // The outer-edge fit cap only lowers the scale, pins the drawn box to a
    // usable edge and never goes below the minimum field scale.
    CHECK(near(fitScaleAt(0.5, 600.0, 400.0, 0.0, 1280.0, false, false, config.shape), 0.5));
    CHECK(near(fitScaleAt(0.5, 1200.0, 400.0, 0.0, 1280.0, false, true, config.shape), 0.4));
    CHECK(near(fitScaleAt(0.5, 80.0, 400.0, 0.0, 1280.0, true, false, config.shape), 0.4));
    CHECK(near(fitScaleAt(0.9, 300.0, 400.0, 0.0, 1280.0, true, false, config.shape), 0.9));
    CHECK(near(fitScaleAt(0.2, 600.0, 400.0, 0.0, 1280.0, true, true, config.shape), 0.2));
    CHECK(near(fitScaleAt(0.5, 1270.0, 400.0, 0.0, 1280.0, false, true, config.shape),
              minScale(config.shape)));
    CHECK(near(fitScaleAt(0.5, 1200.0, 400.0, 100.0, 1180.0, false, true, config.shape),
              minScale(config.shape)));
    CHECK(near(fitScaleAt(0.5, 200.0, 400.0, 100.0, 1180.0, true, false, config.shape), 0.5));

    if (g_failures != 0) {
        std::fprintf(stderr, "%d field-math check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("field math: all checks passed\n");
    return 0;
}
