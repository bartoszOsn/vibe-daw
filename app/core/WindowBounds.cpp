#include "vibe/app/WindowBounds.h"

#include <algorithm>

namespace vibe::app
{
namespace
{
struct AxisFit
{
    int offset = 0; // of the outer window from the work area's start
    int client = 1;
    int minimumClient = 1;
};

/** One axis: `available` work area length, `frameBefore`/`frameAfter` the frame on either side. */
AxisFit fitAxis (int available, int frameBefore, int frameAfter, int preferred, int minimum, int margin)
{
    const auto frame = std::max (0, frameBefore) + std::max (0, frameAfter);
    const auto wanted = std::max (1, minimum);

    // Keep the margin unless it would push the client below its minimum; never let it go negative.
    auto usedMargin = std::max (0, margin);
    if (available - frame - 2 * usedMargin < wanted)
        usedMargin = std::max (0, (available - frame - wanted) / 2);

    const auto room = std::max (1, available - frame - 2 * usedMargin);

    AxisFit fit;
    fit.client = std::clamp (preferred, 1, room);
    fit.minimumClient = std::clamp (minimum, 1, fit.client);
    fit.offset = std::max (0, (available - (fit.client + frame)) / 2);
    return fit;
}
} // namespace

bool WindowRect::contains (const WindowRect& other) const
{
    return other.x >= x && other.y >= y && other.right() <= right() && other.bottom() <= bottom();
}

WindowRect WindowFrame::expand (const WindowRect& client) const
{
    return {client.x - left, client.y - top, client.width + left + right, client.height + top + bottom};
}

InitialWindowBounds computeInitialWindowBounds (const WindowRect& workArea, WindowSize preferred, WindowSize minimum,
                                                WindowFrame frame, int margin)
{
    frame = {std::max (0, frame.top), std::max (0, frame.left), std::max (0, frame.bottom), std::max (0, frame.right)};

    const auto h = fitAxis (workArea.width, frame.left, frame.right, preferred.width, minimum.width, margin);
    const auto v = fitAxis (workArea.height, frame.top, frame.bottom, preferred.height, minimum.height, margin);

    InitialWindowBounds result;
    result.client = {workArea.x + h.offset + frame.left, workArea.y + v.offset + frame.top, h.client, v.client};
    result.outer = frame.expand (result.client);
    result.minimumClient = {h.minimumClient, v.minimumClient};
    return result;
}

std::string describe (const WindowRect& rect)
{
    return std::to_string (rect.x) + "," + std::to_string (rect.y) + "," + std::to_string (rect.width) + "," +
           std::to_string (rect.height);
}
} // namespace vibe::app
