#include "field.h"

#include "config.h"

namespace ultrabolic
{

Bands bandsPx(double width, const Config &config)
{
    return math::bandsPx(width, config.shape);
}

double scaleAt(double x, double width, const Config &config)
{
    return math::scaleAt(x, width, config.shape);
}

double solveFieldScale(double anchorX, double a, double width, const Config &config,
                       double previous, bool preferStash)
{
    return math::solveFieldScale(anchorX, a, width, config.shape, previous, preferStash);
}

} // namespace ultrabolic
