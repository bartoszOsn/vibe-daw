#include "vibe/commands/Gestures.h"

#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"

#include <algorithm>

namespace vibe::commands
{
OpenGesture* GestureRegistry::find (GestureOwner owner, const std::string& id)
{
    const auto it = gestures.find ({owner, id});
    return it != gestures.end() ? &it->second : nullptr;
}

OpenGesture& GestureRegistry::open (OpenGesture gesture)
{
    auto key = std::make_pair (gesture.owner, gesture.id);
    return gestures.insert_or_assign (std::move (key), std::move (gesture)).first->second;
}

std::size_t GestureRegistry::countOf (GestureOwner owner) const
{
    return static_cast<std::size_t> (std::count_if (gestures.begin(), gestures.end(), [owner] (const auto& entry)
                                                    { return entry.first.first == owner; }));
}

std::optional<OpenGesture> GestureRegistry::take (GestureOwner owner, const std::string& id)
{
    const auto it = gestures.find ({owner, id});
    if (it == gestures.end())
        return std::nullopt;
    auto gesture = std::move (it->second);
    gestures.erase (it);
    return gesture;
}

void GestureRegistry::closeForReplacement (std::chrono::steady_clock::time_point now)
{
    forgetIdleClosed (now);
    for (const auto& [key, gesture] : gestures)
        closedByReplacement.insert_or_assign (key, now);
    for (const auto& [key, start] : keptStarts) // their callers may go on, too
        closedByReplacement.insert_or_assign (key, now);
    gestures.clear();
    keptStarts.clear();
}

void GestureRegistry::keepStartValues (const OpenGesture& gesture)
{
    if (gesture.startValues.empty())
        return;
    const auto isOwners = [&gesture] (const auto& entry) { return entry.first.first == gesture.owner; };
    if (static_cast<std::size_t> (std::count_if (keptStarts.begin(), keptStarts.end(), isOwners)) >= maxOpenGestures)
    {
        auto oldest = keptStarts.end();
        for (auto it = keptStarts.begin(); it != keptStarts.end(); ++it)
            if (isOwners (*it) && (oldest == keptStarts.end() || it->second.order < oldest->second.order))
                oldest = it;
        keptStarts.erase (oldest);
    }
    keptStarts.insert_or_assign ({gesture.owner, gesture.id},
                                 KeptStart{gesture.target, gesture.startValues, nextStartSerial()});
}

const std::map<std::string, double>* GestureRegistry::keptStartValues (GestureOwner owner, const std::string& id,
                                                                       const std::string& target) const
{
    const auto it = keptStarts.find ({owner, id});
    return it != keptStarts.end() && it->second.target == target ? &it->second.values : nullptr;
}

void GestureRegistry::forgetStartValues (GestureOwner owner, const std::string& id)
{
    keptStarts.erase ({owner, id});
}

void GestureRegistry::forgetStartValuesOf (GestureOwner owner)
{
    std::erase_if (keptStarts, [owner] (const auto& entry) { return entry.first.first == owner; });
}

bool GestureRegistry::isClosedByReplacement (GestureOwner owner, const std::string& id,
                                             std::chrono::steady_clock::time_point now)
{
    forgetIdleClosed (now);
    const auto it = closedByReplacement.find ({owner, id});
    if (it == closedByReplacement.end())
        return false;
    it->second = now;
    return true;
}

void GestureRegistry::forgetClosedByReplacement (GestureOwner owner, const std::string& id)
{
    closedByReplacement.erase ({owner, id});
}

void GestureRegistry::forgetIdleClosed (std::chrono::steady_clock::time_point now)
{
    std::erase_if (closedByReplacement, [now] (const auto& entry) { return now - entry.second >= gestureIdleTimeout; });
}

std::vector<OpenGesture> GestureRegistry::takeIf (const std::function<bool (const OpenGesture&)>& which)
{
    std::vector<OpenGesture> taken;
    for (auto it = gestures.begin(); it != gestures.end();)
    {
        if (which (it->second))
        {
            taken.push_back (std::move (it->second));
            it = gestures.erase (it);
        }
        else
            ++it;
    }
    std::stable_sort (taken.begin(), taken.end(),
                      [] (const OpenGesture& a, const OpenGesture& b) { return a.lastCall < b.lastCall; });
    return taken;
}

std::vector<OpenGesture*> GestureRegistry::splittable()
{
    std::vector<OpenGesture*> result;
    for (auto& [key, gesture] : gestures)
        if (!gesture.restartPending && gesture.recordUndoStep)
            result.push_back (&gesture);
    std::sort (result.begin(), result.end(),
               [] (const OpenGesture* a, const OpenGesture* b) { return a->startSerial < b->startSerial; });
    return result;
}

namespace gesture_support
{
namespace
{
void checkId (const std::string& id)
{
    if (id.empty() || id.size() > maxGestureIdLength)
        throw CommandFailure (ErrorCode::invalidParams,
                              "params.gesture.id: must be 1 to " + std::to_string (maxGestureIdLength) + " characters",
                              nlohmann::json{{"path", "params.gesture.id"}});
}

void checkRoom (const GestureRegistry& registry, GestureOwner owner)
{
    if (registry.countOf (owner) >= maxOpenGestures)
        throw CommandFailure (ErrorCode::limitExceeded,
                              "Too many open gestures (at most " + std::to_string (maxOpenGestures) +
                                  " per connection); end gestures with phase \"end\"",
                              nlohmann::json{{"what", "gestures"}, {"limit", maxOpenGestures}});
}
} // namespace

void checkNewGesture (CommandContext& context, const schema::Gesture& gesture)
{
    checkId (gesture.id);
    if (gesture.phase == schema::GesturePhase::end)
        return;
    if (context.gestures().find (context.caller(), gesture.id) != nullptr)
        throw CommandFailure (ErrorCode::invalidParams,
                              "params.gesture.id: gesture \"" + gesture.id +
                                  "\" is already open; use a new id for each gesture",
                              nlohmann::json{{"path", "params.gesture.id"}});
    checkRoom (context.gestures(), context.caller());
}

namespace
{
/** `recorder`, skipped while the undo step this command is recording (a creation) is still the newest step. */
model::GestureUndoRecorder unlessCreationIsNewest (CommandContext& context, model::GestureUndoRecorder recorder)
{
    auto& undoManager = context.requireProject().undoManager();
    const auto steps = undoManager.getUndoDescriptions().size();
    const auto created = undoManager.getTimeOfUndoTransaction();
    return [&undoManager, steps, created, inner = std::move (recorder)] (model::GestureRecording& recording)
    {
        const bool creationIsNewest = undoManager.getUndoDescriptions().size() == steps && !undoManager.canRedo() &&
                                      undoManager.getTimeOfUndoTransaction() == created;
        if (!creationIsNewest && inner)
            inner (recording); // else nothing is claimed: a later gesture records its own change
    };
}
} // namespace

std::vector<const OpenGesture*> recordGestureSteps (CommandContext& context, const std::vector<OpenGesture*>& gestures,
                                                    model::GestureRecording& recording)
{
    std::vector<const OpenGesture*> recorded;
    auto* const project = context.project();
    if (project == nullptr || gestures.empty())
        return recorded;

    auto& undoManager = project->undoManager();
    undoManager.beginNewTransaction (juce::String (gestures.front()->method));
    try
    {
        for (auto* gesture : gestures)
        {
            const auto before = undoManager.getNumActionsInCurrentTransaction();
            gesture->recordUndoStep (recording);
            if (undoManager.getNumActionsInCurrentTransaction() > before)
                recorded.push_back (gesture);
        }
        project->settlePendingChanges();
    }
    catch (...)
    {
        undoManager.undoCurrentTransactionOnly();
        return {};
    }
    if (undoManager.getNumActionsInCurrentTransaction() > 0)
        project->savePoint().stepAdded();
    // Split gestures (still open) restart at their next call (OpenGesture); closed ones are discarded anyway.
    for (auto* gesture : gestures)
    {
        gesture->recordUndoStep = {};
        gesture->restartPending = true;
    }
    return recorded;
}

void splitOpenGestures (CommandContext& context, std::string_view method)
{
    const auto open = context.gestures().splittable();
    if (open.empty())
        return;
    auto& undoManager = context.requireProject().undoManager();
    jassert (undoManager.getNumActionsInCurrentTransaction() == 0); // their step comes before the command's
    model::GestureRecording recording;
    recordGestureSteps (context, open, recording);
    undoManager.beginNewTransaction (juce::String (std::string (method)));
}

void openAfterCreation (CommandContext& context, const schema::Gesture& gesture, std::string_view method,
                        const std::string& target, model::GestureUndoRecorder recorder)
{
    if (gesture.phase == schema::GesturePhase::end)
        return;

    context.gestures().forgetClosedByReplacement (context.caller(), gesture.id); // a new gesture (T-080)
    // The creation step: this command's transaction (already holding the creation).
    auto record = unlessCreationIsNewest (context, std::move (recorder));
    auto& opened = context.gestures().open (OpenGesture{context.caller(), gesture.id, std::string (method), target,
                                                        std::move (record), std::chrono::steady_clock::now()});
    opened.startSerial = context.gestures().nextStartSerial();
}

void applyChange (CommandContext& context, const std::optional<schema::Gesture>& gesture, std::string_view method,
                  const std::string& target, const std::function<model::GestureUndoRecorder()>& startRecorder,
                  const std::function<void (model::ChangeMode)>& apply, const std::function<bool()>& create)
{
    if (!gesture)
    {
        apply (model::ChangeMode::undoable);
        return;
    }

    const auto& id = gesture->id;
    checkId (id);

    auto& registry = context.gestures();
    const auto owner = context.caller();
    auto* open = registry.find (owner, id);
    if (open == nullptr && registry.isClosedByReplacement (owner, id, std::chrono::steady_clock::now()))
    {
        // T-080: the gesture was open when the project was replaced (e.g. a fader drag during version.toggleAB). Its
        // value belonged to the old project, so its remaining calls change nothing; "begin" starts a new gesture.
        if (gesture->phase != schema::GesturePhase::begin)
        {
            if (gesture->phase == schema::GesturePhase::end)
                registry.forgetClosedByReplacement (owner, id);
            return;
        }
        registry.forgetClosedByReplacement (owner, id);
    }
    if (open != nullptr && open->target != target)
        throw CommandFailure (ErrorCode::invalidParams,
                              "params.gesture.id: gesture \"" + id + "\" is open for another control (" + open->method +
                                  "); use a new id for each gesture",
                              nlohmann::json{{"path", "params.gesture.id"}});

    // The start value is noted before anything changes (after a creation, from the created value).
    const auto noteStart = [&]() -> model::GestureUndoRecorder
    {
        const bool created = create && create();
        auto recorder = startRecorder();
        if (created)
            return unlessCreationIsNewest (context, std::move (recorder));
        return recorder;
    };

    // T-102 / T-107: the gesture was split by an interleaved undo step (OpenGesture); the rest of it starts from the
    // state that step left (like a new gesture: e.g. an undone master pan fader is created again).
    if (open != nullptr && open->restartPending)
    {
        open->recordUndoStep = noteStart();
        open->restartPending = false;
        open->startSerial = registry.nextStartSerial();
    }

    if (gesture->phase == schema::GesturePhase::end)
    {
        if (open == nullptr)
        {
            apply (model::ChangeMode::undoable); // nothing applied live: an ordinary change
            return;
        }
        apply (model::ChangeMode::live);
        // Into this command's undo transaction. The gesture stays open until its step is recorded: if anything
        // throws before, the command is rolled back and the gesture can still be ended or closed (one step). A
        // failure after this (settling the command) rolls the recorded step back, which restores the start value.
        // Other gestures on this value were split before this command, so there is nothing to share.
        model::GestureRecording recording;
        if (open->recordUndoStep)
            open->recordUndoStep (recording);
        [[maybe_unused]] const auto closed = registry.take (owner, id);
        return;
    }

    // The project now differs from its saved state although no undo step says so yet (review finding 4).
    context.requireProject().savePoint().liveChange();
    if (open == nullptr)
    {
        checkRoom (registry, owner);
        auto recorder = noteStart();
        apply (model::ChangeMode::live);
        open = &registry.open (OpenGesture{owner, id, std::string (method), target, std::move (recorder), {}});
        open->startSerial = registry.nextStartSerial();
    }
    else
        apply (model::ChangeMode::live);
    open->lastCall = std::chrono::steady_clock::now();
}
} // namespace gesture_support
} // namespace vibe::commands
