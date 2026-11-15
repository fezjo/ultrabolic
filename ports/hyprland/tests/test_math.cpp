#include "field_math.hpp"

#include <cmath>
#include <cstdio>
#include <limits>

namespace {

    int g_failures = 0;

    void check(bool condition, const char* what, double got, double want) {
        if (condition)
            return;
        std::fprintf(stderr, "FAIL %s: got %.9f want %.9f\n", what, got, want);
        g_failures++;
    }

    void checkNear(double got, double want, double epsilon, const char* what) {
        check(std::abs(got - want) <= epsilon, what, got, want);
    }

    using namespace ultrabolic::math;

    constexpr double MONITOR = 1920.0;
    constexpr double WINDOW  = 939.0;

    void testCurve() {
        const SShape shape;
        checkNear(exponent(0.0), 0.0, 1e-12, "p(0)");
        checkNear(exponent(0.5), 0.5, 1e-12, "p(0.5)");
        checkNear(exponent(1.0), 1.0, 1e-12, "p(1)");

        // A linear curve passes the anchors, so pin the horizon ease itself.
        constexpr double H = 1e-6;
        checkNear((exponent(H) - exponent(0.0)) / H, 0.0, 1e-4, "p'(0)");
        checkNear((exponent(1.0) - exponent(1.0 - H)) / H, 1.0, 1e-4, "p'(1)");

        checkNear(scaleAt(shape, 0, MONITOR), 1.0, 1e-12, "s(0)");
        checkNear(scaleAt(shape, MONITOR * 2.0 / 3.0, MONITOR), 1.0, 1e-12, "s(horizon)");
        checkNear(scaleAt(shape, 1600.0, MONITOR), 1.0 / 3.0, 1e-9, "s(mid stash)");
        checkNear(scaleAt(shape, MONITOR, MONITOR), 1.0 / 9.0, 1e-9, "s(edge)");
    }

    void testBands() {
        const SShape shape{0.0, 2.0 / 3.0, 1.0 / 3.0, 1.0 / 9.0};
        const auto   bands = ultrabolic::math::bands(shape, MONITOR);
        checkNear(bands.left, 0.0, 1e-9, "bands.left");
        checkNear(bands.center, 1280.0, 1e-9, "bands.center");
        checkNear(bands.right, 640.0, 1e-9, "bands.right");

        const SShape leftOnly{1.0, 0.0, 1.0, 1.0 / 9.0};
        const auto   normalised = ultrabolic::math::bands(leftOnly, 1000.0);
        checkNear(normalised.left, 500.0, 1e-9, "normalised left");
        checkNear(normalised.center, 0.0, 1e-9, "normalised center");
        checkNear(normalised.right, 500.0, 1e-9, "normalised right");

        const SShape empty{0.0, 0.0, 0.0, 1.0 / 9.0};
        const auto   allCenter = ultrabolic::math::bands(empty, 1000.0);
        checkNear(allCenter.center, 1000.0, 1e-9, "empty shape fills center");
    }

    void testTwoSided() {
        const SShape shape{1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0, 1.0 / 9.0};
        checkNear(scaleAt(shape, 0, MONITOR), 1.0 / 9.0, 1e-9, "left edge");
        checkNear(scaleAt(shape, 640, MONITOR), 1.0, 1e-9, "left horizon");
        checkNear(scaleAt(shape, 1280, MONITOR), 1.0, 1e-9, "right horizon");
        checkNear(scaleAt(shape, 1920, MONITOR), 1.0 / 9.0, 1e-9, "right edge");
    }

    void testSolveLeftEdge() {
        const SShape shape;
        const double centreA = WINDOW / 2.0 - 5.0; // grabbed near the left edge
        double       previous = scaleAt(shape, 900 + centreA, MONITOR);

        for (double anchor = 900; anchor <= 1500; anchor += 10) {
            const double scale = solveDragScale(shape, anchor, centreA, MONITOR, previous);
            check(scale >= 0.02 && scale <= 1.0, "left-edge scale range", scale, 1.0);
            checkNear(scaleAt(shape, anchor + centreA * scale, MONITOR), scale, 1e-4, "left-edge equilibrium");
            check(std::abs(scale - previous) < 0.2, "left-edge continuity", scale, previous);
            previous = scale;
        }
    }

    void testSolveRightEdge() {
        const SShape shape;
        const double centreA = WINDOW / 2.0 - (WINDOW - 5.0); // grabbed near the right edge
        double       previous = scaleAt(shape, 1800 + centreA, MONITOR);

        for (double anchor = 1800; anchor >= 1200; anchor -= 10) {
            const double scale = solveDragScale(shape, anchor, centreA, MONITOR, previous);
            check(scale >= 0.02 && scale <= 1.0, "right-edge scale range", scale, 1.0);
            const double error = std::abs(scaleAt(shape, anchor + centreA * scale, MONITOR) - scale);
            check(error < 1e-3, "right-edge equilibrium", error, 0.0);
            previous = scale;
        }
    }

    void testSolveCappedEdges() {
        const SShape leftQuarter{0.25, 0.75, 0.0, 0.25};
        const SShape rightQuarter{0.0, 0.75, 0.25, 0.25};
        const SUsableEdges LEFT{.left = 34.0, .right = MONITOR, .clampLeft = true};
        const SUsableEdges RIGHT{.left = 0.0, .right = MONITOR - 34.0, .clampRight = true};

        const auto sweep = [&](const SShape& shape, const SUsableEdges& edges, double from, double to) {
            for (const double a : {-300.0, -100.0, 0.0, 100.0, 300.0}) {
                double previous = effectiveScaleAt(shape, from, MONITOR, WINDOW, edges);
                for (double anchor = from; anchor <= to; anchor += 20.0) {
                    const double scale = solveDragScale(shape, anchor, a, MONITOR, previous, WINDOW, edges);
                    const double error = std::abs(effectiveScaleAt(shape, anchor + a * scale, MONITOR, WINDOW, edges) - scale);
                    check(error < 1e-6, "capped drag root", error, 0.0);
                    previous = scale;
                }
            }
        };

        sweep(leftQuarter, LEFT, 0.0, 500.0);
        sweep(rightQuarter, RIGHT, MONITOR - 500.0, MONITOR);
    }

    void testEffectiveScale() {
        const SShape rightOnly{0.0, 2.0 / 3.0, 1.0 / 3.0, 1.0 / 9.0};
        const SShape leftQuarter{0.25, 0.75, 0.0, 0.25};
        const SShape rightQuarter{0.0, 0.75, 0.25, 0.25};

        // Without a cap the effective scale is exactly the field scale.
        checkNear(effectiveScaleAt(rightOnly, 1700.0, MONITOR, 0.0), scaleAt(rightOnly, 1700.0, MONITOR), 1e-12,
                  "no cap matches field");

        // A narrow window is below the fit cap and keeps the field scale.
        const double NARROW = effectiveScaleAt(leftQuarter, 200.0, MONITOR, 500.0, {.left = 34.0, .right = MONITOR, .clampLeft = true});
        checkNear(NARROW, scaleAt(leftQuarter, 200.0, MONITOR), 1e-9, "narrow uses field scale");
        check(NARROW < 1.0, "narrow is in the stash", NARROW, 1.0);

        // A wide window is capped: its drawn box stays pinned at the usable
        // edge while it shrinks, instead of settling at 1:1.
        const double WIDE_LEFT_CENTRES[] = {200.0, 300.0, 480.0};
        for (const double centre : WIDE_LEFT_CENTRES) {
            const double s = effectiveScaleAt(leftQuarter, centre, MONITOR, 1008.0, {.left = 34.0, .right = MONITOR, .clampLeft = true});
            checkNear(centre - 1008.0 * s / 2.0, 34.0, 0.05, "wide left pinned");
            check(s < 1.0, "wide left scaled", s, 1.0);
        }
        checkNear(effectiveScaleAt(leftQuarter, 700.0, MONITOR, 1008.0, {.left = 34.0, .right = MONITOR, .clampLeft = true}), 1.0, 1e-12, "focus band uncapped");

        // Right mirror.
        const double WIDE_RIGHT_CENTRES[] = {1720.0, 1600.0};
        for (const double centre : WIDE_RIGHT_CENTRES) {
            const double s = effectiveScaleAt(rightQuarter, centre, MONITOR, 1008.0, {.right = MONITOR - 34.0, .clampRight = true});
            checkNear(centre + 1008.0 * s / 2.0, MONITOR - 34.0, 0.05, "wide right pinned");
            check(s < 1.0, "wide right scaled", s, 1.0);
        }

        // The drag solver uses the same capped scale. Grab off-centre so the
        // cap binds at an interior root; a centre grab makes the equation
        // single-root and would pass even if the cap were ignored.
        const double anchor = 200.0;
        const double a      = 100.0;
        const double s      = solveDragScale(leftQuarter, anchor, a, MONITOR, 0.5, 1008.0, {.left = 34.0, .right = MONITOR, .clampLeft = true});
        const double centre = anchor + a * s;
        checkNear(effectiveScaleAt(leftQuarter, centre, MONITOR, 1008.0, {.left = 34.0, .right = MONITOR, .clampLeft = true}), s, 1e-4, "capped drag equilibrium");
        check(scaleAt(leftQuarter, centre, MONITOR) > s + 1e-3, "capped drag uses the fit cap", scaleAt(leftQuarter, centre, MONITOR), s);
    }

}

int main() {
    testCurve();
    testBands();
    testTwoSided();
    testSolveLeftEdge();
    testSolveRightEdge();
    testSolveCappedEdges();
    testEffectiveScale();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }

    std::puts("all math tests passed");
    return 0;
}
