#pragma once

#include "vibe/model/Project.h"
#include "vibe/schema/Commands.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace vibe::versioning
{
/**
    Differences between two project states (version.diff, T-081).

    A state is the project.get snapshot of a project (tempo, time signature, loop, tracks with clips, devices,
    mixer, sends and automation summaries, master) plus the values of every device's parameters and the sounds of every
    sampler (T-147). Items are matched
    by their stable ids: tracks, clips (project-wide, so a clip moved to another track is a move), devices (within
    their chain), parameters (within their device), sends (track + return track) and automation targets (track +
    target id). The open project's fields that describe the file rather than the state (dirty, name, path, ab) are
    ignored.

    Changes inside an added or removed track (its clips, devices, sends, automation, mixer) are not listed; the
    track's change counts them. A clip moved into an added track or out of a removed one is still a clipMoved.
    Layers (T-138) are not compared in detail before T-143: a track whose layers differ has one trackLayers change.
    Order: tempo, time signature, loop; removed tracks; then each track of `to` in arrangement order (track, layers,
    mixer, sends, removed clips, clips, devices, parameters, automation); then the master.

    Message thread only (diffStateOf reads plugins); diffStates is pure.
*/

/** A project state to compare. */
struct DiffState
{
    schema::Project project;
    /** The reported parameters (device.listParameters) of every device, also in layers, by device id. */
    std::map<std::string, std::vector<schema::DeviceParameter>> parameters;
    /** The sounds (sampler.getSounds) of every sampler, by device id. */
    std::map<std::string, std::vector<schema::SamplerSound>> samplerSounds;
};

/** The state of `project` (its snapshot and device parameters). Changes nothing. */
[[nodiscard]] DiffState diffStateOf (model::Project& project);

/** Default number of listed changes (version.diff maxChanges; the schema allows 1..1000). */
inline constexpr std::size_t defaultMaxChanges = 200;

struct DiffResult
{
    /** The first maxChanges changes in diff order. */
    std::vector<schema::VersionChange> changes;
    /** All changes found (>= changes.size()). */
    std::int64_t changeCount = 0;
    bool truncated = false;
    /** Short English summary of all changes; "No changes" if there are none. */
    std::string summary;
};

/** The changes from `from` to `to`, listing at most `maxChanges` of them. */
[[nodiscard]] DiffResult diffStates (const DiffState& from, const DiffState& to,
                                     std::size_t maxChanges = defaultMaxChanges);
} // namespace vibe::versioning
