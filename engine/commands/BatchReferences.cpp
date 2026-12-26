#include "BatchReferences.h"

#include "vibe/commands/CommandDispatcher.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace vibe::commands
{
namespace
{
constexpr const char* resultKey = "$result";
constexpr const char* pathKey = "path";

/** What `value` is, short enough for a message: an object by its field names, a list by its length. */
std::string describe (const nlohmann::json& value)
{
    if (value.is_object())
    {
        if (value.empty())
            return "an empty object";
        std::string names;
        for (const auto& item : value.items())
            names += (names.empty() ? "" : ", ") + item.key();
        return "an object with " + names;
    }
    if (value.is_array())
    {
        if (value.empty())
            return "an empty list";
        return "a list of " + std::to_string (value.size()) + (value.size() == 1 ? " item" : " items") + ", [0] is " +
               (value.front().is_array() ? "a list" : describe (value.front()));
    }
    constexpr std::size_t longest = 80;
    if (value.is_string() && value.get_ref<const std::string&>().size() > longest)
        return "a long string";
    return value.dump();
}

bool containsReference (const nlohmann::json& value)
{
    return isBatchReference (value) ||
           (value.is_structured() && std::any_of (value.begin(), value.end(), containsReference));
}

/** About the length of `value` as JSON text. Stops counting above `limit`. */
std::size_t textSize (const nlohmann::json& value, std::size_t limit)
{
    constexpr std::size_t scalar = 8;
    constexpr std::size_t punctuation = 2;
    if (value.is_string())
        return value.get_ref<const std::string&>().size() + punctuation;
    if (!value.is_structured())
        return scalar;
    std::size_t size = punctuation;
    for (auto item = value.begin(); item != value.end() && size <= limit; ++item)
        size += (value.is_object() ? item.key().size() + 2 * punctuation : 1) + textSize (*item, limit - size);
    return size;
}

class Resolver
{
public:
    Resolver (const std::vector<BatchStep>& stepsBefore, std::size_t commandsInBatch, ReferenceUse& useOfBatch)
        : earlier (stepsBefore)
        , batchSize (commandsInBatch)
        , use (useOfBatch)
    {
    }

    void resolveIn (nlohmann::json& value)
    {
        if (isBatchReference (value))
        {
            const auto paramPath = currentPath();
            const auto& found = valueOf (value, paramPath);
            countUse (found, paramPath);
            value = nlohmann::json (found); // a copy: never searched for references itself
            return;
        }
        if (value.is_object())
            for (auto item = value.begin(); item != value.end(); ++item)
                resolveBelow (item.value(), {&item.key(), 0});
        else if (value.is_array())
            for (std::size_t i = 0; i < value.size(); ++i)
                resolveBelow (value[i], {nullptr, i});
    }

    std::vector<ResolvedReference> resolved;

private:
    /** A field name, or a position in a list. */
    struct PathPart
    {
        const std::string* name;
        std::size_t position;
    };

    void resolveBelow (nlohmann::json& value, PathPart part)
    {
        if (!value.is_structured())
            return;
        path.push_back (part);
        resolveIn (value);
        path.pop_back();
    }

    /** Written only for a reference: params can have many values, and names of any length. */
    std::string currentPath() const
    {
        std::string text = "params";
        for (const auto& part : path)
            text += part.name != nullptr ? "." + *part.name : "[" + std::to_string (part.position) + "]";
        return text;
    }

    [[noreturn]] static void fail (const std::string& paramPath, const std::string& reason,
                                   nlohmann::json data = nlohmann::json::object())
    {
        data["path"] = paramPath;
        throw CommandFailure (ErrorCode::invalidParams, paramPath + ": " + reason, std::move (data));
    }

    /** Before the value is copied. The path counts, too: it is kept for error messages. */
    void countUse (const nlohmann::json& value, const std::string& paramPath)
    {
        if (++use.references > maxBatchReferences)
            fail (paramPath,
                  "too many references: at most " + std::to_string (maxBatchReferences) +
                      " in one batch; use several batches",
                  {{"limit", maxBatchReferences}});
        const auto left = maxReferencedBytes - use.bytes;
        const auto size = paramPath.size() + textSize (value, left);
        if (size > left)
            fail (paramPath,
                  "the references of this batch insert too much: at most " + std::to_string (maxReferencedBytes) +
                      " bytes of JSON in all; refer to single fields instead of whole objects, or use several batches",
                  {{"limit", maxReferencedBytes}});
        use.bytes += size;
    }

    const BatchStep& stepOf (const nlohmann::json& reference, const std::string& paramPath) const
    {
        const auto index = referencedCommand (reference);
        if (!index)
            fail (paramPath, "$result must be the position (0, 1, ...) of an earlier command of the batch, got " +
                                 describe (reference.at (resultKey)));
        if (*index < earlier.size())
            return earlier[*index];
        const auto usable = earlier.empty() ? std::string ("this is the first command, so there is no result yet")
                                            : "here $result can be 0 to " + std::to_string (earlier.size() - 1);
        fail (paramPath, "$result " + std::to_string (*index) +
                             (*index < batchSize
                                  ? " is not an earlier command; "
                                  : " does not exist, the batch has " + std::to_string (batchSize) + " commands; ") +
                             usable);
    }

    const nlohmann::json& valueOf (const nlohmann::json& reference, const std::string& paramPath)
    {
        const auto& step = stepOf (reference, paramPath);
        const auto name =
            "the result of command " + std::to_string (*referencedCommand (reference)) + " (" + step.method + ")";
        const auto contents = name + " is " + describe (step.result);

        const auto path = reference.find (pathKey);
        if (path == reference.end() || !path->is_string() || path->get_ref<const std::string&>().empty())
            fail (paramPath, "a reference needs a path into the result, e.g. \"clip.id\"; " + contents);
        if (reference.size() != 2)
            fail (paramPath, "a reference has only $result and path; " + contents);

        const nlohmann::json* value = &step.result;
        const nlohmann::json* parent = value;
        const auto& text = path->get_ref<const std::string&>();
        std::string reached; // the part of the path that exists
        std::string_view rest = text;
        while (!rest.empty())
        {
            const auto where = reached.empty() ? contents : reached + " in " + name + " is " + describe (*value);
            const auto [part, isIndex] = takePart (rest, reached.empty());
            if (part.empty())
                fail (paramPath, "the path \"" + text + "\" is not written like \"tracks[0].clips[1].id\"; " + where);

            const nlohmann::json* next = nullptr;
            if (value->is_array())
            {
                const auto position = parsePosition (part);
                if (position && *position < value->size())
                    next = &(*value)[*position];
            }
            else if (value->is_object() && !isIndex)
            {
                if (const auto found = value->find (part); found != value->end())
                    next = &*found;
            }
            if (next == nullptr)
                fail (paramPath, "there is no \"" + text + "\": " + where);
            parent = value;
            value = next;
            reached = text.substr (0, text.size() - rest.size());
        }
        auto meaning = "\"" + text + "\" in " + name + " is " + describe (*value);
        if (parent != value && parent->is_object())
            meaning += ", next to it: " + describe (*parent);
        resolved.push_back (
            {paramPath, std::move (meaning), value->is_string() ? value->get<std::string>() : std::string()});
        return *value;
    }

    /** Takes the next part off the path: a name, or a position as "[0]" or ".0". An empty part: wrongly written. */
    static std::pair<std::string, bool> takePart (std::string_view& rest, bool first)
    {
        if (rest.front() == '[')
        {
            const auto end = rest.find (']');
            if (end == std::string_view::npos)
                return {};
            const std::string part (rest.substr (1, end - 1));
            rest.remove_prefix (end + 1);
            return {parsePosition (part) ? part : std::string(), true};
        }
        if (!first)
        {
            if (rest.front() != '.')
                return {};
            rest.remove_prefix (1);
        }
        const std::string part (rest.substr (0, rest.find_first_of (".[")));
        rest.remove_prefix (part.size());
        return {part, false};
    }

    static std::optional<std::size_t> parsePosition (const std::string& text)
    {
        constexpr std::size_t mostDigits = 9;
        if (text.empty() || text.size() > mostDigits ||
            !std::all_of (text.begin(), text.end(), [] (char c) { return c >= '0' && c <= '9'; }))
            return std::nullopt;
        return static_cast<std::size_t> (std::stoul (text));
    }

    const std::vector<BatchStep>& earlier;
    const std::size_t batchSize;
    ReferenceUse& use;
    std::vector<PathPart> path; ///< to the value that is looked at
};

/** The field of the error's data with the id that was not found. */
const char* missingIdKey (ErrorCode code)
{
    switch (code)
    {
    case ErrorCode::trackNotFound:
        return "trackId";
    case ErrorCode::clipNotFound:
        return "clipId";
    case ErrorCode::noteNotFound:
        return "noteId";
    case ErrorCode::deviceNotFound:
        return "deviceId";
    default:
        return nullptr;
    }
}

/** T-212: "No clip with id ..." does not say which param it was, nor that the reference led to e.g. a track. */
void explainMissingId (CommandError& error, const char* key, const std::vector<ResolvedReference>& references)
{
    const auto id = error.data.find (key);
    if (id == error.data.end() || !id->is_string() || id->get_ref<const std::string&>().empty())
        return;
    const ResolvedReference* wrong = nullptr;
    for (const auto& reference : references)
    {
        if (reference.id != id->get_ref<const std::string&>())
            continue;
        // The same id can be in several params: the one with the name of the error's field is meant.
        const bool sameName = reference.paramPath == std::string ("params.") + key;
        if (wrong == nullptr || sameName)
            wrong = &reference;
    }
    if (wrong != nullptr)
        error.message += " (" + wrong->paramPath + ": " + wrong->meaning + ")";
}
} // namespace

bool isBatchReference (const nlohmann::json& value)
{
    return value.is_object() && value.contains (resultKey);
}

std::optional<std::size_t> referencedCommand (const nlohmann::json& value)
{
    if (!isBatchReference (value))
        return std::nullopt;
    const auto& index = value.at (resultKey);
    // Like an integer field of the schema: 1.0 is 1.
    if (!index.is_number())
        return std::nullopt;
    const auto number = index.get<double>();
    constexpr double most = 1.0e9;
    if (!(number >= 0.0 && number <= most) || number != static_cast<double> (static_cast<std::size_t> (number)))
        return std::nullopt;
    return static_cast<std::size_t> (number);
}

std::vector<ResolvedReference> resolveBatchReferences (nlohmann::json& params, const std::vector<BatchStep>& earlier,
                                                       std::size_t batchSize, ReferenceUse& use)
{
    if (isBatchReference (params))
        throw CommandFailure (ErrorCode::invalidParams,
                              "params: a reference stands for a value in params, not for all of them",
                              nlohmann::json{{"path", "params"}});
    if (!containsReference (params))
        return {};
    Resolver resolver (earlier, batchSize, use);
    resolver.resolveIn (params);
    return std::move (resolver.resolved);
}

void explainBatchReference (CommandError& error, const std::vector<ResolvedReference>& references)
{
    if (!error.data.is_object())
        return;
    if (const auto* const key = missingIdKey (error.code))
    {
        explainMissingId (error, key, references);
        return;
    }
    if (error.code != ErrorCode::invalidParams)
        return;
    const auto path = error.data.find ("path");
    if (path == error.data.end() || !path->is_string())
        return;
    const auto& wrong = path->get_ref<const std::string&>();
    for (const auto& reference : references)
    {
        const auto& own = reference.paramPath;
        // The value itself, or something in it.
        if (wrong.compare (0, own.size(), own) == 0 &&
            (wrong.size() == own.size() || wrong[own.size()] == '.' || wrong[own.size()] == '['))
        {
            error.message += " (" + reference.meaning + ")";
            return;
        }
    }
}
} // namespace vibe::commands
