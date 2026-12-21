#include "vibe/model/Automation.h"

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Clips.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>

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

/** Updates the parameter's automation stream now, and its owner's state if that is a fader. */
void refreshParameter (tracktion::AutomatableParameter& parameter)
{
    parameter.updateStream();
    if (auto* fader = dynamic_cast<audio::TrackFaderPlugin*> (parameter.getPlugin()))
        fader->updateAutomationState();
}

tracktion::PluginList& chainOf (tracktion::Edit& edit, tracktion::AudioTrack* track)
{
    return track != nullptr ? track->pluginList : edit.getMasterPluginList();
}

AutomationTargetRef makeTarget (tracktion::AudioTrack* track, std::string id, Kind kind, std::string name,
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

std::vector<AutomationTargetRef> mixerTargets (tracktion::Edit& edit, tracktion::AudioTrack* track)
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

std::vector<AutomationTargetRef> sendTargets (tracktion::AudioTrack& track)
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

std::vector<AutomationTargetRef> deviceTargets (tracktion::AudioTrack* track, tracktion::Plugin& plugin)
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

std::vector<AutomationTargetRef> automationTargets (tracktion::Edit& edit, tracktion::AudioTrack* track)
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

std::optional<AutomationTargetRef> findAutomationTarget (tracktion::Edit& edit, tracktion::AudioTrack* track,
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

std::vector<schema::AutomationSummary> automationSummary (tracktion::Edit& edit, tracktion::AudioTrack* track)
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
                              double endBeat, std::vector<AutomationPointValue> points)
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

    writeCurve (parameter, desired);
    refreshParameter (parameter);
    return true;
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
        }

        if (auto* fader = dynamic_cast<audio::TrackFaderPlugin*> (plugin))
            fader->updateAutomationState();
    }
}
} // namespace vibe::model
