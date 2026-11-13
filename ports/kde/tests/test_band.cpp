// Unit tests for the drag-highlight band geometry. The function is pure, so it
// runs without KWin or a compositor.
#include "band.h"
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
        std::fprintf(stderr, "test_band.cpp:%d: check failed: %s\n", line, expression);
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
    // A uniform field (shMin = 1) in the focus band: rows are at
    // height/2 + k * CELL. kc = 0, span = 2 covers k = -2..2.
    const BandSpan uniform = highlightBand(720.0, 1.0, 0, 2, 1.0, 2.0);
    CHECK(uniform.valid);
    CHECK(near(uniform.top, 360.0 - 200.0 - 4.0));
    CHECK(near(uniform.bottom, 360.0 + 200.0 + 4.0));

    // A deep-stash band where sh varies between smin and 1. kc = -8, span = 3
    // covers k = -11..-5. The top is bounded by the shallowest row (kMax at
    // smin); the bottom by the deepest row (kMin at smin).
    const BandSpan stash = highlightBand(720.0, 1.0 / 9.0, -8, 3, 1.0, 2.0);
    CHECK(stash.valid);
    CHECK(near(stash.top, 0.0)); // the kMin * 1.0 extreme is above the output
    CHECK(near(stash.bottom, 360.0 - 5.0 * CELL / 9.0 + 4.0));

    // The pen width is converted from device pixels into logical units.
    const BandSpan wide = highlightBand(720.0, 1.0, 0, 1, 0.5, 10.0);
    CHECK(wide.valid);
    CHECK(near(wide.top, 360.0 - 100.0 - (10.0 / 0.5 + 2.0)));
    CHECK(near(wide.bottom, 360.0 + 100.0 + (10.0 / 0.5 + 2.0)));

    // A band entirely above or below the output is rejected.
    const BandSpan above = highlightBand(720.0, 1.0, -20, 1, 1.0, 2.0);
    CHECK(!above.valid);
    const BandSpan below = highlightBand(720.0, 1.0, 20, 1, 1.0, 2.0);
    CHECK(!below.valid);

    // Invalid arguments are rejected.
    CHECK(!highlightBand(0.0, 1.0, 0, 1, 1.0, 2.0).valid);
    CHECK(!highlightBand(720.0, 1.0, 0, -1, 1.0, 2.0).valid);

    // Every row position for sh in [shMin, 1] is inside the returned span.
    for (const int kc : {-8, -2, 0, 3, 9}) {
        for (const int span : {0, 1, 3, 6}) {
            for (const double shMin : {0.111, 0.25, 1.0}) {
                const BandSpan band = highlightBand(720.0, shMin, kc, span, 0.9, 2.6);
                if (!band.valid) {
                    continue;
                }
                for (double k = kc - span; k <= kc + span; k += 1.0) {
                    for (const double sh : {shMin, (shMin + 1.0) / 2.0, 1.0}) {
                        const double y = 360.0 + k * CELL * sh;
                        if (y < 0.0 || y > 720.0) {
                            continue;
                        }
                        CHECK(y >= band.top - 1e-9);
                        CHECK(y <= band.bottom + 1e-9);
                    }
                }
            }
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d highlight-band check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("highlight band: all checks passed\n");
    return 0;
}
