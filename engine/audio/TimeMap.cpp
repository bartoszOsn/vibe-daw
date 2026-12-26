#include "vibe/audio/TimeMap.h"

#include <algorithm>
#include <cstddef>
#include <limits>

namespace vibe::audio
{
namespace
{
/** On the straight line through a and b. */
double between (double x, double x0, double y0, double x1, double y1)
{
    return y0 + (x - x0) * (y1 - y0) / (x1 - x0);
}
} // namespace

double TimeMap::targetAt (double source) const
{
    if (points.empty())
        return source * outside;
    const auto next = std::upper_bound (points.begin(), points.end(), source,
                                        [] (double value, const TimeMapPoint& point) { return value < point.source; });
    if (next == points.begin())
        return next->target + (source - next->source) * outside;
    const auto& last = *(next - 1);
    if (next == points.end())
        return last.target + (source - last.source) * outside;
    return between (source, last.source, last.target, next->source, next->target);
}

double TimeMap::sourceAt (double target) const
{
    if (points.empty())
        return target / outside;
    const auto next = std::upper_bound (points.begin(), points.end(), target,
                                        [] (double value, const TimeMapPoint& point) { return value < point.target; });
    if (next == points.begin())
        return next->source + (target - next->target) / outside;
    const auto& last = *(next - 1);
    if (next == points.end())
        return last.source + (target - last.target) / outside;
    return between (target, last.target, last.source, next->target, next->source);
}

std::vector<TimeMapPoint> TimeMap::simplified (double length, double tolerance) const
{
    std::vector<TimeMapPoint> all{{0.0, targetAt (0.0)}};
    for (const auto& point : points)
        if (point.source > 0.0 && point.source < length)
            all.push_back (point);
    all.push_back ({length, targetAt (length)});

    // From each kept point, the slopes that pass all points since then within the tolerance.
    std::vector<TimeMapPoint> kept{all.front()};
    auto lowest = -std::numeric_limits<double>::infinity(), highest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < all.size(); ++i)
    {
        const auto slopeTo = [&] (const TimeMapPoint& point, double shift)
        { return (point.target + shift - kept.back().target) / (point.source - kept.back().source); };
        if (const auto slope = slopeTo (all[i], 0.0); slope < lowest || slope > highest)
        {
            kept.push_back (all[i - 1]);
            lowest = -std::numeric_limits<double>::infinity();
            highest = std::numeric_limits<double>::infinity();
        }
        lowest = std::max (lowest, slopeTo (all[i], -tolerance));
        highest = std::min (highest, slopeTo (all[i], tolerance));
    }
    kept.push_back (all.back());
    return kept;
}
} // namespace vibe::audio
