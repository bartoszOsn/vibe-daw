#include "vibe/commands/Previews.h"

#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"

#include <algorithm>
#include <exception>

namespace vibe::commands
{
PreviewRegistry::Pause::Pause (PreviewRegistry& previews)
    : registry (previews)
{
    if (registry.pauses++ == 0)
        registry.takeBack();
}

PreviewRegistry::Pause::~Pause()
{
    if (--registry.pauses == 0)
        registry.showAgain();
}

void PreviewRegistry::takeBack()
{
    for (auto shown = previews.rbegin(); shown != previews.rend(); ++shown)
        if (const auto restore = std::exchange (shown->restore, {}))
            restore();
}

void PreviewRegistry::showAgain() noexcept
{
    for (auto& shown : previews)
    {
        try
        {
            shown.restore = shown.preview.apply();
        }
        catch (const std::exception& error)
        {
            juce::Logger::writeToLog (juce::String ("Vibe DAW: a preview could not be shown: ") + error.what());
        }
    }
}

Preview* PreviewRegistry::find (GestureOwner owner, const std::string& id)
{
    const auto it = std::find_if (previews.begin(), previews.end(), [&] (const Shown& shown)
                                  { return shown.preview.owner == owner && shown.preview.id == id; });
    return it != previews.end() ? &it->preview : nullptr;
}

std::size_t PreviewRegistry::countOf (GestureOwner owner) const
{
    return static_cast<std::size_t> (std::count_if (previews.begin(), previews.end(), [owner] (const Shown& shown)
                                                    { return shown.preview.owner == owner; }));
}

void PreviewRegistry::show (Preview preview)
{
    const Pause pause (*this);
    if (auto* existing = find (preview.owner, preview.id))
        *existing = std::move (preview);
    else
        previews.push_back ({std::move (preview), {}});
}

std::vector<std::string> PreviewRegistry::removeIf (const std::function<bool (const Preview&)>& which)
{
    std::vector<std::string> methods;
    if (std::none_of (previews.begin(), previews.end(), [&] (const Shown& shown) { return which (shown.preview); }))
        return methods;
    const Pause pause (*this);
    std::erase_if (previews,
                   [&] (const Shown& shown)
                   {
                       if (!which (shown.preview))
                           return false;
                       methods.push_back (shown.preview.method);
                       return true;
                   });
    return methods;
}

void PreviewRegistry::closeForReplacement (std::chrono::steady_clock::time_point now)
{
    for (const auto& shown : previews)
        closedByReplacement.insert_or_assign ({shown.preview.owner, shown.preview.id}, now);
    previews.clear();
}

bool PreviewRegistry::isClosedByReplacement (GestureOwner owner, const std::string& id,
                                             std::chrono::steady_clock::time_point now)
{
    std::erase_if (closedByReplacement, [now] (const auto& entry) { return now - entry.second >= previewIdleTimeout; });
    const auto it = closedByReplacement.find ({owner, id});
    if (it == closedByReplacement.end())
        return false;
    it->second = now;
    return true;
}

void PreviewRegistry::forgetClosedByReplacement (GestureOwner owner, const std::string& id)
{
    closedByReplacement.erase ({owner, id});
}

namespace gesture_support
{
void applyPreviewed (CommandContext& context, const std::optional<schema::Gesture>& gesture, PreviewedChange change)
{
    if (!gesture)
    {
        change.check();
        (void)change.apply (model::ChangeMode::undoable);
        return;
    }

    const auto& id = gesture->id;
    checkId (id);
    auto& previews = context.previews();
    const auto owner = context.caller();
    const auto now = std::chrono::steady_clock::now();
    const bool ends = gesture->phase == schema::GesturePhase::end;
    const auto remove = [&]
    {
        (void)previews.removeIf (
            [&] (const Preview& preview)
            { return preview.owner == owner && preview.id == id && preview.method == change.method; });
    };

    auto* open = previews.find (owner, id);
    if (open == nullptr && gesture->phase != schema::GesturePhase::begin &&
        previews.isClosedByReplacement (owner, id, now))
    {
        // As for gestures (T-080): the call belongs to the project that was open before.
        if (ends)
            previews.forgetClosedByReplacement (owner, id);
        return;
    }
    if (ends && change.cancels)
        return remove();

    const auto* const other = context.gestures().find (owner, id);
    if (other != nullptr || (open != nullptr && open->target != change.target))
        throw CommandFailure (ErrorCode::invalidParams,
                              "params.gesture.id: gesture \"" + id + "\" is open for something else (" +
                                  (other != nullptr ? other->method : open->method) +
                                  "); use a new id for each gesture",
                              nlohmann::json{{"path", "params.gesture.id"}});

    if (!ends && open != nullptr && open->variant == change.variant)
    {
        open->lastCall = now; // the caller only says that it is still there
        return;
    }
    change.check();
    if (ends)
    {
        // The dispatcher has paused the previews for this command (CommandDispatcher::run), so this is an ordinary
        // change of the notes as they are in the project.
        (void)change.apply (model::ChangeMode::undoable);
        return remove();
    }

    if (open == nullptr && previews.countOf (owner) >= maxOpenGestures)
        throw CommandFailure (ErrorCode::limitExceeded,
                              "Too many open gestures (at most " + std::to_string (maxOpenGestures) +
                                  " per connection); end gestures with phase \"end\"",
                              nlohmann::json{{"what", "gestures"}, {"limit", maxOpenGestures}});
    previews.forgetClosedByReplacement (owner, id);
    previews.show (Preview{owner, id, std::string (change.method), change.target, change.variant,
                           [apply = std::move (change.apply)] { return apply (model::ChangeMode::live); }, now});
}
} // namespace gesture_support
} // namespace vibe::commands
