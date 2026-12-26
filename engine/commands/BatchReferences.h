#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace vibe::commands
{
struct CommandError;

/**
    References in the commands of an edit.batch (T-212, docs/decisions/T-212.md): {"$result": 0, "path": "clip.id"} in
    the params of a command stands for that value in the result of command 0 of the same batch.

    What a reference stands for is known only while the batch runs. Whatever looks into the commands before that must
   ask isBatchReference() and expect any value the referenced command can return.
*/
[[nodiscard]] bool isBatchReference (const nlohmann::json& value);

/** The position of the command that `value` refers to, if it is a reference that names one. */
[[nodiscard]] std::optional<std::size_t> referencedCommand (const nlohmann::json& value);

/** One command that ran, for references to its result. */
struct BatchStep
{
    std::string method;
    nlohmann::json result;
};

/** A reference that was replaced by its value. */
struct ResolvedReference
{
    std::string paramPath; ///< where it was, e.g. "params.trackId"
    std::string meaning;   ///< for an error message: what it refers to, its value and what else is there
    std::string id;        ///< the value if it is text, e.g. the id of a track
};

/** What the references of one batch may insert. A reference is short and its value can be long, so without a limit a
    small request could use up the memory. Far above what a real batch needs (ADR T-212-3). */
constexpr std::size_t maxBatchReferences = 10'000;
constexpr std::size_t maxReferencedBytes = 4 * 1024 * 1024; ///< as JSON text; like the largest request of a client

/** What the references of a batch inserted so far. */
struct ReferenceUse
{
    std::size_t references = 0;
    std::size_t bytes = 0;
};

/** Replaces every reference in `params`, also inside arrays and objects, by its value. `batchSize` is the number of
    commands in the batch, `use` counts for all of them. Throws CommandFailure (invalid_params, data.path like
    "params.trackId") for a wrong one and for one above the limits. */
[[nodiscard]] std::vector<ResolvedReference> resolveBatchReferences (nlohmann::json& params,
                                                                     const std::vector<BatchStep>& earlier,
                                                                     std::size_t batchSize, ReferenceUse& use);

/** If the command refused a value that came from a reference (invalid_params, or an id that it did not find), adds to
    the message what it was. */
void explainBatchReference (CommandError& error, const std::vector<ResolvedReference>& references);
} // namespace vibe::commands
