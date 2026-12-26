#pragma once

#include <utility>
#include <vector>

namespace vibe::audio
{
/** A place in a recording (seconds) and where it is heard (seconds, or another unit). */
struct TimeMapPoint
{
    double source = 0.0;
    double target = 0.0;
    bool operator== (const TimeMapPoint&) const = default;
};

/**
    Where each moment of a recording is heard (T-134): straight lines between the points, and `slope` (target per source
    second) before the first and after the last one. Without points it is a constant stretch from 0 on. Both values of
    the points must increase strictly.
*/
class TimeMap final
{
public:
    explicit TimeMap (double slopeOutside = 1.0, std::vector<TimeMapPoint> pointsToUse = {})
        : outside (slopeOutside)
        , points (std::move (pointsToUse))
    {
    }

    [[nodiscard]] double targetAt (double source) const;
    [[nodiscard]] double sourceAt (double target) const;

    /** The map of a recording of `length` seconds as few points, from source 0 to `length`: none of those that were
       left out is moved by more than `tolerance` (target). */
    [[nodiscard]] std::vector<TimeMapPoint> simplified (double length, double tolerance) const;

private:
    double outside;
    std::vector<TimeMapPoint> points;
};
} // namespace vibe::audio
