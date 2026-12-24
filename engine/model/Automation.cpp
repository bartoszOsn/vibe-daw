#include "vibe/model/Automation.h"

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Clips.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <utility>

namespace vibe::model
{
namespace
{
using Kind = schema::AutomationTargetKind;

constexpr double beatTolerance = 1.0e-9;

const std::string volumeTargetId = "volume";
const std::string panTargetId = "pan";
const std::string sendPrefix = "send:";
const std::string devicePrefix = "device:";

double roundTo (double value, double scale)
{
    return std::round (value * scale) / scale + 0.0; // + 0.0: no -0
}

bool isFaderKind (Kind kind)
{
    return kind == Kind::volume || kind == Kind::send;
}

/** Curve value (what Tracktion stores) for a value in the clients' unit. */
float toCurveValue (const AutomationTargetRef& target, double value)
{
    switch (target.kind)
    {
    case Kind::volume:
    case Kind::send:
        return value <= automationMinValue (target.kind)
                   ? 0.0f
                   : tracktion::decibelsToVolumeFaderPosition (
                         static_cast<float> (std::min (value, automationMaxValue (target.kind))));
    case Kind::pan:
        return static_cast<float> (std::clamp (value, -1.0, 1.0));
    case Kind::deviceParameter:
        return target.parameter->valueRange.convertFrom0to1 (static_cast<float> (std::clamp (value, 0.0, 1.0)));
    }
    return 0.0f;
}

/** Value in the clients' unit (rounded as reported) for a curve value. */
double fromCurveValue (const AutomationTargetRef& target, float curveValue)
{
    switch (target.kind)
    {
    case Kind::volume:
    case Kind::send:
    {
        const auto db = std::clamp (static_cast<double> (tracktion::volumeFaderPositionToDB (curveValue)),
                                    automationMinValue (target.kind), automationMaxValue (target.kind));
        return roundTo (db, 1.0e4);
    }
    case Kind::pan:
        return roundTo (std::clamp (static_cast<double> (curveValue), -1.0, 1.0), 1.0e4);
    case Kind::deviceParameter:
        return roundTo (
            std::clamp (static_cast<double> (target.parameter->valueRange.convertTo0to1 (curveValue)), 0.0, 1.0),
            1.0e6);
    }
    return 0.0;
}

/** A point as Tracktion stores it. */
struct StoredPoint
{
    double seconds = 0.0;
    float value = 0.0f;
    float curve = 0.0f;

    bool operator== (const StoredPoint&) const = default;
};

std::vector<StoredPoint> storedPoints (const tracktion::AutomatableParameter& parameter)
{
    std::vector<StoredPoint> result;
    const auto& curve = parameter.getCurve();
    for (int i = 0; i < curve.getNumPoints(); ++i)
    {
        const auto point = curve.getPoint (i);
        result.push_back (StoredPoint{point.time.inSeconds(), point.value, point.curve});
    }
    return result;
}

double beatOf (tracktion::Edit& edit, double seconds)
{
    return edit.tempoSequence.toBeats (tracktion::TimePosition::fromSeconds (seconds)).inBeats();
}

double secondsOf (tracktion::Edit& edit, double beat)
{
    return edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (beat)).inSeconds();
}

/** Writes `points` as the whole curve of `parameter` (records the changes in the UndoManager). */
void writeCurve (tracktion::AutomatableParameter& parameter, const std::vector<StoredPoint>& points)
{
    auto& curve = parameter.getCurve();
    auto* undoManager = &parameter.getEdit().getUndoManager();

    // A curve without points is never bypassed (Automation.h): drop the flag before the last point goes, so that new
    // points later start enabled.
    if (points.empty() && curve.state.hasProperty (tracktion::IDs::bypass))
        curve.state.removeProperty (tracktion::IDs::bypass, undoManager);

    for (int i = curve.getNumPoints(); --i >= 0;)
        curve.removePoint (i);
    for (const auto& point : points)
        curve.addPoint (tracktion::TimePosition::fromSeconds (point.seconds), point.value, point.curve);

    // Keep the points at their beat positions when the tempo changes (Tracktion remaps only plugins with this flag).
    if (!points.empty())
    {
        auto& owner = parameter.automatableEditElement;
        if (!owner.remapOnTempoChange.get())
            owner.remapOnTempoChange.setValue (true, undoManager);
    }
}

/**
    T-102: writes `points` as the whole curve of `parameter` outside the undo history (a live gesture, or the undo
    action of one). The existing point entries are changed in place and only the surplus is added or removed at the
    end (the gesture's undo action puts the original entries back, see CurveState). Attaches the curve to its plugin as
    Tracktion does, but an empty curve stays attached until the gesture's step is recorded (T-197): undo steps find a
    plugin's curves by their index, so a gesture that clears a curve and fills it again must not move it behind the
    others.
*/
void writeCurveLive (tracktion::AutomatableParameter& parameter, const std::vector<StoredPoint>& points)
{
    auto& curve = parameter.getCurve();
    auto state = curve.state;

    if (points.empty() && state.hasProperty (tracktion::IDs::bypass))
        state.removeProperty (tracktion::IDs::bypass, nullptr);

    const auto count = static_cast<int> (points.size());
    const auto common = std::min (state.getNumChildren(), count);
    for (int i = 0; i < common; ++i)
    {
        auto child = state.getChild (i);
        const auto& point = points[static_cast<std::size_t> (i)];
        child.setProperty (tracktion::IDs::t, point.seconds, nullptr);
        child.setProperty (tracktion::IDs::v, point.value, nullptr);
        child.setProperty (tracktion::IDs::c, point.curve, nullptr);
    }
    for (int i = state.getNumChildren(); --i >= count;)
        state.removeChild (i, nullptr);
    for (auto i = static_cast<std::size_t> (common); i < points.size(); ++i)
        state.appendChild (
            tracktion::AutomationCurve::AutomationPoint (tracktion::TimePosition::fromSeconds (points[i].seconds),
                                                         points[i].value, points[i].curve)
                .toValueTree(),
            nullptr);

    // Tracktion keeps a curve with points as a child of its plugin's state.
    if (auto parent = curve.parentState; count > 0 && parent.isValid() && state.getParent() != parent)
        parent.appendChild (state, nullptr);

    if (count > 0)
    {
        auto& owner = parameter.automatableEditElement;
        if (!owner.remapOnTempoChange.get())
            owner.remapOnTempoChange.setValue (true, nullptr);
    }
}

/** Updates the parameter's automation stream now, and its owner's state if that is a fader. */
void refreshParameter (tracktion::AutomatableParameter& parameter)
{
    parameter.updateStream();
    if (auto* fader = dynamic_cast<audio::TrackFaderPlugin*> (parameter.getPlugin()))
        fader->updateAutomationState();
}

tracktion::PluginList& chainOf (tracktion::Edit& edit, tracktion::Track* track)
{
    return track != nullptr ? track->pluginList : edit.getMasterPluginList();
}

/** Everything of a curve that a gesture can change and its undo step restores (T-102). */
struct CurveState
{
    /** The point entries themselves (POINT children of the curve's state). Undo actions recorded before or after
        the gesture refer to these objects (e.g. a tempo change's remap sets their times), so undo/redo of the
        gesture puts these very entries back, not copies. */
    std::vector<juce::ValueTree> entries;
    std::vector<StoredPoint> points; ///< their values
    bool bypassed = false;           ///< IDs::bypass set (automation switched off)
    bool remapOnTempoChange = false; ///< the owner's flag (writeCurve sets it)
    bool attached = false;           ///< the curve is a child of its plugin's state (see writeCurveLive)

    /** Same values (what plays and is reported); the entries may be other objects. */
    [[nodiscard]] bool sameValues (const CurveState& other) const
    {
        return points == other.points && bypassed == other.bypassed && remapOnTempoChange == other.remapOnTempoChange;
    }

    [[nodiscard]] bool operator== (const CurveState& other) const
    {
        return sameValues (other) && entries == other.entries && attached == other.attached;
    }
};

CurveState curveStateOf (tracktion::AutomatableParameter& parameter)
{
    const auto& state = parameter.getCurve().state;
    CurveState result;
    for (int i = 0; i < state.getNumChildren(); ++i)
        result.entries.push_back (state.getChild (i));
    result.points = storedPoints (parameter);
    result.bypassed = state.hasProperty (tracktion::IDs::bypass);
    result.remapOnTempoChange = parameter.automatableEditElement.remapOnTempoChange.get();
    result.attached = state.getParent().isValid();
    return result;
}

/** The children of the state that holds the curve while it is attached: its plugin's curves and other parts. */
std::vector<juce::ValueTree> siblingsOf (tracktion::AutomatableParameter& parameter)
{
    const auto& parent = parameter.getCurve().parentState;
    std::vector<juce::ValueTree> result;
    for (int i = 0; i < parent.getNumChildren(); ++i)
        result.push_back (parent.getChild (i));
    return result;
}

/** T-197: attaches the curve before the first child that follows it in `order`, outside the undo history. */
void attachCurve (tracktion::AutomatableParameter& parameter, const std::vector<juce::ValueTree>& order)
{
    auto parent = parameter.getCurve().parentState;
    const auto state = parameter.getCurve().state;
    int index = -1;
    if (auto next = std::find (order.begin(), order.end(), state); next != order.end())
        while (index < 0 && ++next != order.end())
            index = parent.indexOf (*next);
    parent.addChild (state, index, nullptr); // -1: at the end
}

/** Gives the curve exactly `wanted` (its entries, values and, by `order`, its place), outside the undo history. */
void restoreCurveState (tracktion::AutomatableParameter& parameter, const CurveState& wanted,
                        const std::vector<juce::ValueTree>& order)
{
    auto state = parameter.getCurve().state;
    auto parent = parameter.getCurve().parentState;
    if (wanted.attached && parent.isValid() && state.getParent() != parent)
        attachCurve (parameter, order);
    bool sameEntries = state.getNumChildren() == static_cast<int> (wanted.entries.size());
    for (int i = 0; sameEntries && i < state.getNumChildren(); ++i)
        sameEntries = state.getChild (i) == wanted.entries[static_cast<std::size_t> (i)];
    if (!sameEntries)
    {
        state.removeAllChildren (nullptr);
        for (auto entry : wanted.entries)
        {
            if (entry.getParent().isValid())
                entry = entry.createCopy(); // only if the curve itself was recreated meanwhile
            state.appendChild (entry, nullptr);
        }
    }
    writeCurveLive (parameter, wanted.points); // the entries' values
    if (!wanted.attached && parent.isValid() && state.getParent() == parent)
        parent.removeChild (state, nullptr);
    if (wanted.bypassed && !state.hasProperty (tracktion::IDs::bypass))
        state.setProperty (tracktion::IDs::bypass, true, nullptr);
    else if (!wanted.bypassed && state.hasProperty (tracktion::IDs::bypass))
        state.removeProperty (tracktion::IDs::bypass, nullptr);
    auto& owner = parameter.automatableEditElement;
    if (owner.remapOnTempoChange.get() != wanted.remapOnTempoChange)
    {
        if (wanted.remapOnTempoChange)
            owner.remapOnTempoChange.setValue (true, nullptr);
        else
            owner.remapOnTempoChange.resetToDefault (nullptr); // no property, as before writeCurve set it
    }
    refreshParameter (parameter);
}

AutomationTargetRef makeTarget (tracktion::Track* track, std::string id, Kind kind, std::string name,
                                tracktion::AutomatableParameter* parameter)
{
    AutomationTargetRef target;
    target.id = std::move (id);
    target.kind = kind;
    target.name = std::move (name);
    target.track = track;
    target.parameter = parameter;
    return target;
}

std::vector<AutomationTargetRef> mixerTargets (tracktion::Edit& edit, tracktion::Track* track)
{
    std::vector<AutomationTargetRef> result;
    auto* fader = findFader (chainOf (edit, track));

    tracktion::AutomatableParameter* volume = nullptr;
    if (track != nullptr)
        volume = fader != nullptr ? &fader->volumeParameter() : nullptr;
    else if (auto master = edit.getMasterVolumePlugin())
        volume = master->volParam.get();

    result.push_back (makeTarget (track, volumeTargetId, Kind::volume, "Volume", volume));
    result.push_back (
        makeTarget (track, panTargetId, Kind::pan, "Pan", fader != nullptr ? &fader->panParameter() : nullptr));
    return result;
}

std::vector<AutomationTargetRef> sendTargets (tracktion::Track& track)
{
    std::vector<AutomationTargetRef> result;
    for (auto* plugin : track.pluginList)
    {
        auto* send = dynamic_cast<tracktion::AuxSendPlugin*> (plugin);
        if (send == nullptr)
            continue;
        auto* returnTrack = findReturnTrack (track.edit, send->busNumber.get());
        if (returnTrack == nullptr)
            continue; // not reported (Sends.h)
        const auto returnId = returnTrack->itemID.toString().toStdString();
        auto target = makeTarget (&track, sendPrefix + returnId, Kind::send,
                                  "Send to " + returnTrack->getName().toStdString(), send->gain.get());
        target.returnTrackId = returnId;
        result.push_back (std::move (target));
    }
    return result;
}

std::vector<AutomationTargetRef> deviceTargets (tracktion::Track* track, tracktion::Plugin& plugin)
{
    std::vector<AutomationTargetRef> result;
    const auto device = toSchemaDevice (plugin);
    if (!device)
        return result;
    for (auto& parameter : automatableDeviceParameters (plugin))
    {
        auto target = makeTarget (track, devicePrefix + device->id + ":" + parameter.id, Kind::deviceParameter,
                                  device->name + ": " + parameter.name, parameter.parameter);
        target.deviceId = device->id;
        target.parameterId = parameter.id;
        result.push_back (std::move (target));
    }
    return result;
}

/** FNV-1a 64-bit over the canonical text of the reported points. */
std::string pointsHash (const std::vector<schema::AutomationPoint>& points)
{
    std::uint64_t hash = 14695981039346656037ULL;
    char buffer[128];
    for (const auto& point : points)
    {
        std::snprintf (buffer, sizeof (buffer), "%.17g|%.17g|%.17g;", point.beat, point.value_, point.curve);
        for (const char* c = buffer; *c != 0; ++c)
        {
            hash ^= static_cast<unsigned char> (*c);
            hash *= 1099511628211ULL;
        }
    }
    std::snprintf (buffer, sizeof (buffer), "%016llx", static_cast<unsigned long long> (hash));
    return buffer;
}

std::vector<schema::AutomationPoint> reportedPoints (tracktion::Edit& edit, const AutomationTargetRef& target)
{
    std::vector<schema::AutomationPoint> result;
    if (target.parameter == nullptr)
        return result;
    for (const auto& point : storedPoints (*target.parameter))
    {
        schema::AutomationPoint reported;
        reported.beat = roundBeats (beatOf (edit, point.seconds));
        reported.value_ = fromCurveValue (target, point.value);
        reported.curve = roundTo (point.curve, 1.0e6);
        result.push_back (reported);
    }
    return result;
}

bool hasPoints (const tracktion::AutomatableParameter& parameter)
{
    return parameter.getCurve().getNumPoints() > 0;
}

/** The parameter of target `targetId` of channel `channelId` (a track id or "master"), or nullptr. */
tracktion::AutomatableParameter* findTargetParameter (tracktion::Edit& edit, const std::string& channelId,
                                                      const std::string& targetId)
{
    tracktion::Track* track = nullptr;
    if (!isMasterId (channelId))
    {
        track = findTrack (edit, channelId);
        if (track == nullptr)
            return nullptr;
    }
    const auto target = findAutomationTarget (edit, track, targetId);
    return target ? target->parameter : nullptr;
}

/** Undo action of a curve that a gesture changed outside the undo history (T-102). The target is looked up on
    every undo/redo (its plugin may have been recreated by undo meanwhile). */
class CurveChangeAction final : public juce::UndoableAction
{
public:
    CurveChangeAction (tracktion::Edit& editToUse, std::string channel, std::string target, CurveState before,
                       CurveState after, std::vector<juce::ValueTree> siblings)
        : edit (editToUse)
        , channelId (std::move (channel))
        , targetId (std::move (target))
        , oldState (std::move (before))
        , newState (std::move (after))
        , order (std::move (siblings))
    {
    }

    bool perform() override
    {
        // When recorded, the curve already has the new state, but an empty one is still attached.
        apply (newState);
        return true;
    }

    bool undo() override
    {
        apply (oldState);
        return true;
    }

    int getSizeInUnits() override
    {
        return static_cast<int> (sizeof (*this) +
                                 (oldState.points.size() + newState.points.size()) * sizeof (StoredPoint));
    }

private:
    tracktion::Edit& edit; // the UndoManager holding this action belongs to the Edit
    const std::string channelId;
    const std::string targetId;
    const CurveState oldState;
    const CurveState newState;
    const std::vector<juce::ValueTree> order; ///< siblingsOf() while the curve was attached

    void apply (const CurveState& wanted)
    {
        auto* parameter = findTargetParameter (edit, channelId, targetId);
        if (parameter != nullptr && !(curveStateOf (*parameter) == wanted))
            restoreCurveState (*parameter, wanted, order);
    }
};
} // namespace

double automationMinValue (schema::AutomationTargetKind kind) noexcept
{
    switch (kind)
    {
    case Kind::volume:
    case Kind::send:
        return audio::TrackFaderPlugin::minVolumeDb;
    case Kind::pan:
        return -1.0;
    case Kind::deviceParameter:
        return 0.0;
    }
    return 0.0;
}

double automationMaxValue (schema::AutomationTargetKind kind) noexcept
{
    return isFaderKind (kind) ? static_cast<double> (audio::TrackFaderPlugin::maxVolumeDb) : 1.0;
}

std::string automationUnit (schema::AutomationTargetKind kind)
{
    switch (kind)
    {
    case Kind::volume:
    case Kind::send:
        return "dB";
    case Kind::pan:
        return "";
    case Kind::deviceParameter:
        return "normalized";
    }
    return "";
}

std::vector<AutomationTargetRef> automationTargets (tracktion::Edit& edit, tracktion::Track* track)
{
    auto result = mixerTargets (edit, track);
    if (track != nullptr)
        for (auto& target : sendTargets (*track))
            result.push_back (std::move (target));
    for (auto* plugin : devicePlugins (chainOf (edit, track)))
        for (auto& target : deviceTargets (track, *plugin))
            result.push_back (std::move (target));
    return result;
}

std::optional<AutomationTargetRef> findAutomationTarget (tracktion::Edit& edit, tracktion::Track* track,
                                                         std::string_view targetId)
{
    // Only the matching group is enumerated (device parameters can be many).
    if (targetId == volumeTargetId || targetId == panTargetId)
        return mixerTargets (edit, track)[targetId == volumeTargetId ? 0 : 1];

    if (targetId.starts_with (sendPrefix))
    {
        if (track != nullptr)
            for (auto& target : sendTargets (*track))
                if (target.id == targetId)
                    return target;
        return std::nullopt;
    }

    if (targetId.starts_with (devicePrefix))
    {
        const auto rest = targetId.substr (devicePrefix.size());
        const auto colon = rest.find (':');
        if (colon == std::string_view::npos)
            return std::nullopt;
        const auto deviceId = rest.substr (0, colon);
        for (auto* plugin : devicePlugins (chainOf (edit, track)))
            if (plugin->itemID.toString().toStdString() == deviceId)
                for (auto& target : deviceTargets (track, *plugin))
                    if (target.id == targetId)
                        return target;
    }
    return std::nullopt;
}

tracktion::AutomatableParameter& ensureAutomationParameter (tracktion::Edit& edit, AutomationTargetRef& target)
{
    if (target.parameter == nullptr)
    {
        // Only a track's volume/pan can lack a parameter (no fader yet); the master's pan fader likewise.
        auto& fader = ensureFader (chainOf (edit, target.track));
        if (target.kind == Kind::volume && target.track != nullptr)
            target.parameter = &fader.volumeParameter();
        else if (target.kind == Kind::pan)
            target.parameter = &fader.panParameter();
    }
    if (target.parameter == nullptr)
        throw std::runtime_error ("Tracktion has no parameter for automation target " + target.id);
    return *target.parameter;
}

schema::AutomationTarget toSchemaTarget (const AutomationTargetRef& target)
{
    schema::AutomationTarget result;
    result.target = target.id;
    result.kind = target.kind;
    result.name = target.name;
    result.unit = automationUnit (target.kind);
    result.minValue = automationMinValue (target.kind);
    result.maxValue = automationMaxValue (target.kind);
    result.returnTrackId = target.returnTrackId;
    result.deviceId = target.deviceId;
    result.parameterId = target.parameterId;
    result.pointCount = automationPointCount (target);
    result.enabled = isAutomationEnabled (target);
    return result;
}

schema::AutomationLane automationLane (tracktion::Edit& edit, const AutomationTargetRef& target)
{
    schema::AutomationLane lane;
    lane.target = target.id;
    lane.name = target.name;
    lane.unit = automationUnit (target.kind);
    lane.enabled = isAutomationEnabled (target);
    lane.points = reportedPoints (edit, target);
    return lane;
}

std::vector<schema::AutomationSummary> automationSummary (tracktion::Edit& edit, tracktion::Track* track)
{
    std::vector<schema::AutomationSummary> result;
    const auto add = [&] (const AutomationTargetRef& target)
    {
        if (target.parameter == nullptr || !hasPoints (*target.parameter))
            return;
        const auto points = reportedPoints (edit, target);
        result.push_back (schema::AutomationSummary{target.id, isAutomationEnabled (target),
                                                    static_cast<std::int64_t> (points.size()), pointsHash (points)});
    };

    for (const auto& target : mixerTargets (edit, track))
        add (target);
    if (track != nullptr)
        for (const auto& target : sendTargets (*track))
            add (target);
    for (auto* plugin : devicePlugins (chainOf (edit, track)))
    {
        // Enumerating a device's reported parameters is only needed if one of its parameters has points.
        const auto parameters = plugin->getAutomatableParameters();
        if (std::none_of (parameters.begin(), parameters.end(),
                          [] (const tracktion::AutomatableParameter* parameter) { return hasPoints (*parameter); }))
            continue;
        for (const auto& target : deviceTargets (track, *plugin))
            add (target);
    }
    return result;
}

bool isAutomationEnabled (const AutomationTargetRef& target)
{
    if (target.parameter == nullptr || !hasPoints (*target.parameter))
        return true;
    return !static_cast<bool> (target.parameter->getCurve().state.getProperty (tracktion::IDs::bypass, false));
}

int automationPointCount (const AutomationTargetRef& target)
{
    return target.parameter != nullptr ? target.parameter->getCurve().getNumPoints() : 0;
}

bool replaceAutomationPoints (tracktion::Edit& edit, const AutomationTargetRef& target, double startBeat,
                              double endBeat, std::vector<AutomationPointValue> points, ChangeMode mode)
{
    auto& parameter = *target.parameter;
    const auto existing = storedPoints (parameter);

    // Kept points before and after the range; the new points (sorted, equal beats in the given order) in between.
    std::vector<StoredPoint> before;
    std::vector<StoredPoint> after;
    for (const auto& point : existing)
    {
        const auto beat = beatOf (edit, point.seconds);
        if (beat < startBeat - beatTolerance)
            before.push_back (point);
        else if (beat > endBeat + beatTolerance)
            after.push_back (point);
    }

    std::stable_sort (points.begin(), points.end(),
                      [] (const AutomationPointValue& a, const AutomationPointValue& b) { return a.beat < b.beat; });

    auto desired = before;
    for (const auto& point : points)
        desired.push_back (StoredPoint{secondsOf (edit, point.beat), toCurveValue (target, point.value),
                                       static_cast<float> (std::clamp (point.curve, -1.0, 1.0))});
    desired.insert (desired.end(), after.begin(), after.end());

    if (desired == existing)
        return false;

    if (mode == ChangeMode::live)
        writeCurveLive (parameter, desired);
    else
        writeCurve (parameter, desired);
    refreshParameter (parameter);
    return true;
}

GestureUndoRecorder automationUndoRecorder (tracktion::Edit& edit, std::string channelId,
                                            const AutomationTargetRef& target)
{
    return [&edit, channelId = std::move (channelId), targetId = target.id,
            start = curveStateOf (*target.parameter)] (GestureRecording& recording)
    {
        auto* parameter = findTargetParameter (edit, channelId, targetId);
        if (parameter == nullptr)
            return; // removed from the project meanwhile
        if (!recording.claim ("curve:" + channelId + ":" + targetId))
            return; // T-197: recorded from the start of an older gesture
        auto now = curveStateOf (*parameter);
        auto order = siblingsOf (*parameter);
        if (now.points.empty())
            now.attached = start.attached && start.points.empty(); // detached below (see writeCurveLive)
        if (now.sameValues (start))
        {
            // Back where it started: no undo step, but the curve gets its own entries and place back (see CurveState).
            if (!(curveStateOf (*parameter) == start))
                restoreCurveState (*parameter, start, order);
            return;
        }
        // The UndoManager takes ownership and performs the action (which only detaches an empty curve).
        edit.getUndoManager().perform (
            std::make_unique<CurveChangeAction> (edit, channelId, targetId, start, std::move (now), std::move (order))
                .release());
    };
}

bool removeAutomationPoints (tracktion::Edit& edit, const AutomationTargetRef& target, std::optional<double> startBeat,
                             std::optional<double> endBeat)
{
    if (target.parameter == nullptr)
        return false;
    auto& parameter = *target.parameter;
    const auto existing = storedPoints (parameter);

    std::vector<StoredPoint> kept;
    for (const auto& point : existing)
    {
        const auto beat = beatOf (edit, point.seconds);
        const auto inRange =
            (!startBeat || beat >= *startBeat - beatTolerance) && (!endBeat || beat <= *endBeat + beatTolerance);
        if (!inRange)
            kept.push_back (point);
    }
    if (kept.size() == existing.size())
        return false;

    writeCurve (parameter, kept);
    refreshParameter (parameter);
    return true;
}

bool setAutomationEnabled (const AutomationTargetRef& target, bool enabled)
{
    if (target.parameter == nullptr || isAutomationEnabled (target) == enabled)
        return false;

    auto& parameter = *target.parameter;
    auto& state = parameter.getCurve().state;
    auto* undoManager = &parameter.getEdit().getUndoManager();
    // Written through the UndoManager (the curve's CachedValue writes without undo); "enabled" = no property.
    if (enabled)
        state.removeProperty (tracktion::IDs::bypass, undoManager);
    else
        state.setProperty (tracktion::IDs::bypass, true, undoManager);

    refreshParameter (parameter);
    return true;
}

void refreshAutomation (tracktion::Edit& edit)
{
    if (edit.isLoading())
        return;

    for (auto* plugin : tracktion::getAllPlugins (edit, true))
    {
        // isAutomationNeeded(): the plugin had an active stream, so its parameters' modifier lists exist and
        // isAutomationActive() allocates nothing new.
        const auto pluginActive = plugin->isAutomationNeeded();
        for (auto* parameter : plugin->getAutomatableParameters())
        {
            // Building the stream of a curve without points (removed) lets the parameter follow its explicit value
            // (the value set with a command) again. A switched-off curve keeps its stream (it then plays the explicit
            // value); let the parameter take that value now as well. Records nothing (AutomationState.h).
            if (hasPoints (*parameter) || (pluginActive && parameter->isAutomationActive()))
                parameter->updateStream();
            if (hasPoints (*parameter) && !audio::followsAutomation (*parameter))
                audio::followExplicitValue (*parameter);
            // T-197: without a stream nothing did that yet if the undo step took the last point. A hosted plugin would
            // keep the point's value until Tracktion's timer, and the next command, gesture or undo step would take it
            // for the value that was set.
            if (!hasPoints (*parameter) &&
                !juce::exactlyEqual (parameter->getCurrentValue(), parameter->getCurrentExplicitValue()))
                audio::followExplicitValue (*parameter);
        }

        if (auto* fader = dynamic_cast<audio::TrackFaderPlugin*> (plugin))
            fader->updateAutomationState();
    }
}
} // namespace vibe::model
