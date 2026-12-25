#include "vibe/model/DevicePresets.h"

#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <set>
#include <system_error>
#include <utility>

namespace vibe::model
{
namespace
{
constexpr const char* programPrefix = "program:";
constexpr const char* filePrefix = "file:";

/** .vstpreset header: "VST3", int32 version, 32 ASCII characters of the class id, int64 chunk list offset. */
constexpr size_t classIdOffset = 8;
constexpr size_t classIdLength = 32;
constexpr size_t headerSize = classIdOffset + classIdLength + 8;

juce::AudioPluginInstance* hostedInstance (tracktion::Plugin& plugin)
{
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    return external != nullptr ? external->getAudioPluginInstance() : nullptr;
}

schema::DevicePreset programPreset (int index, std::string name)
{
    schema::DevicePreset preset;
    preset.id = programPrefix + std::to_string (index);
    preset.name = std::move (name);
    preset.kind = schema::DevicePresetKind::program;
    return preset;
}

/** The index in the id of a "program" preset. */
int programIndex (const schema::DevicePreset& preset)
{
    return juce::String (preset.id.substr (std::strlen (programPrefix))).getIntValue();
}

/** Loads a built-in device's factory preset: every parameter gets the preset's value or its default. */
bool loadBuiltinPreset (tracktion::Plugin& plugin, const BuiltinDeviceType& type, const schema::DevicePreset& preset)
{
    const auto index = programIndex (preset);
    if (preset.kind != schema::DevicePresetKind::program || index < 0 ||
        std::cmp_greater_equal (index, type.presets.size()))
        return false;
    const auto& values = type.presets[static_cast<std::size_t> (index)].values;
    for (const auto& parameter : deviceParameters (plugin))
    {
        const auto value = std::find_if (values.begin(), values.end(),
                                         [&parameter] (const auto& v) { return v.parameterId == parameter.id; });
        if (!setDeviceParameterValue (plugin, parameter.id,
                                      value != values.end() ? value->value : parameter.defaultValue.value(),
                                      ChangeMode::undoable))
            return false;
    }
    return true;
}

/** Reads (or writes) a hosted VST3 plugin's state in the .vstpreset format through JUCE's VST3 client extension. */
struct Vst3PresetVisitor final : juce::ExtensionsVisitor
{
    const juce::MemoryBlock* presetToSet = nullptr; ///< set: write this preset; nullptr: read the current state
    juce::MemoryBlock preset;
    bool vst3 = false;
    bool applied = false;

    void visitVST3Client (const VST3Client& client) override
    {
        vst3 = true;
        if (presetToSet != nullptr)
            applied = client.setPreset (*presetToSet);
        else
            preset = client.getPreset();
    }
};

/** The VST3 class id of a hosted VST3 plugin (from the preset JUCE writes for it), or nullopt. getPreset() reads
    the whole component and controller state, so processing is suspended around it like in captureState(). */
std::optional<std::string> pluginClassId (juce::AudioPluginInstance& instance)
{
    Vst3PresetVisitor visitor;
    instance.suspendProcessing (true);
    instance.getExtensions (visitor);
    instance.suspendProcessing (false);
    if (!visitor.vst3)
        return std::nullopt;
    return detail::vstPresetClassId (visitor.preset.getData(), visitor.preset.getSize());
}

std::optional<std::string> fileClassId (const juce::File& file)
{
    juce::FileInputStream stream (file);
    if (!stream.openedOk())
        return std::nullopt;
    char header[headerSize] = {};
    if (stream.read (header, static_cast<int> (headerSize)) != static_cast<int> (headerSize))
        return std::nullopt;
    return detail::vstPresetClassId (header, headerSize);
}

/** The plugin's folder under a preset root: <root>/<vendor>/<plugin name>. */
juce::File pluginPresetFolder (const juce::File& root, const juce::PluginDescription& description)
{
    return root.getChildFile (juce::File::createLegalFileName (description.manufacturerName))
        .getChildFile (juce::File::createLegalFileName (description.name));
}

/** The file's path with all symlinks resolved, used to list a file reached through several links once; the
    path itself if it cannot be resolved. */
std::string canonicalPath (const juce::File& file)
{
    const auto utf8 = file.getFullPathName().toStdString();
    std::error_code error;
    const auto canonical =
        std::filesystem::canonical (std::filesystem::path (std::u8string (utf8.begin(), utf8.end())), error);
    if (error)
        return utf8;
    const auto result = canonical.u8string();
    return {result.begin(), result.end()};
}

/** The plugin's whole state as Tracktion's flush/restore use it: program number and state chunk. */
struct PluginState
{
    int program = -1; ///< -1: the plugin has no programs
    juce::MemoryBlock chunk;
};

PluginState captureState (juce::AudioPluginInstance& instance)
{
    PluginState state;
    if (instance.getNumPrograms() > 0)
        state.program = instance.getCurrentProgram();
    instance.suspendProcessing (true);
    instance.getStateInformation (state.chunk);
    instance.suspendProcessing (false);
    return state;
}

/** Applies a captured state in the order ExternalPlugin::restorePluginStateFromValueTree() uses: the program
    first, then the chunk (which wins). setStateInformation also re-reads the parameter values from the plugin. */
void applyState (juce::AudioPluginInstance& instance, const PluginState& state)
{
    if (state.program >= 0 && state.program < instance.getNumPrograms() &&
        state.program != instance.getCurrentProgram())
        instance.setCurrentProgram (state.program);
    if (state.chunk.getSize() == 0)
        return;
    instance.suspendProcessing (true);
    instance.setStateInformation (state.chunk.getData(), static_cast<int> (state.chunk.getSize()));
    instance.suspendProcessing (false);
}

/** Undo action of device.loadPreset (see DevicePresets.h). */
class PresetLoadAction final : public juce::UndoableAction
{
public:
    PresetLoadAction (tracktion::Edit& editToUse, juce::String device, PluginState before,
                      std::vector<ParameterValue> commandValuesBefore, PluginState after)
        : edit (editToUse)
        , deviceId (std::move (device))
        , oldState (std::move (before))
        , oldCommandValues (std::move (commandValuesBefore))
        , newState (std::move (after))
    {
    }

    bool perform() override
    {
        apply (newState, nullptr);
        return true;
    }

    bool undo() override
    {
        apply (oldState, &oldCommandValues);
        return true;
    }

    int getSizeInUnits() override
    {
        return static_cast<int> (sizeof (*this) + oldState.chunk.getSize() + newState.chunk.getSize());
    }

private:
    /** Automated parameters (T-211) get `commandValues`, or the values the plugin has with `state` if it is nullptr. */
    void apply (const PluginState& state, const std::vector<ParameterValue>* commandValues) const
    {
        const auto location = findDevice (edit, deviceId.toStdString());
        if (!location)
            return;
        auto& plugin = *location->plugin;
        auto* instance = hostedInstance (plugin);
        if (instance == nullptr)
            return;
        std::vector<ParameterValue> values;
        {
            const PlayedValuesHold hold (plugin);
            applyState (*instance, state);
            values = commandValues != nullptr ? *commandValues : automatedPluginValues (plugin);
        }
        applyHostedParameterValues (plugin, values);
    }

    tracktion::Edit& edit;
    const juce::String deviceId;
    const PluginState oldState;
    const std::vector<ParameterValue> oldCommandValues; ///< of the parameters automated then
    const PluginState newState;
};
} // namespace

std::vector<juce::File> standardVst3PresetRoots()
{
    using juce::File;
#if JUCE_WINDOWS
    return {File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("VST3 Presets"),
            File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("VST3 Presets"),
            File::getSpecialLocation (File::commonApplicationDataDirectory).getChildFile ("VST3 Presets")};
#elif JUCE_MAC
    return {File::getSpecialLocation (File::userHomeDirectory).getChildFile ("Library/Audio/Presets"),
            File ("/Library/Audio/Presets"), File ("/Network/Library/Audio/Presets")};
#else
    return {File::getSpecialLocation (File::userHomeDirectory).getChildFile (".vst3/presets"),
            File ("/usr/share/vst3/presets"), File ("/usr/local/share/vst3/presets")};
#endif
}

std::vector<schema::DevicePreset> deviceProgramPresets (tracktion::Plugin& plugin)
{
    std::vector<schema::DevicePreset> presets;
    if (const auto* type = builtinDeviceTypeOf (plugin))
        for (const auto& preset : type->presets)
            presets.push_back (programPreset (static_cast<int> (presets.size()), std::string (preset.name)));

    auto* instance = hostedInstance (plugin);
    if (instance == nullptr)
        return presets;

    for (int i = 0; i < instance->getNumPrograms(); ++i)
    {
        const auto name = instance->getProgramName (i).toStdString();
        presets.push_back (programPreset (i, name.empty() ? "Program " + std::to_string (i + 1) : name));
    }
    return presets;
}

std::vector<schema::DevicePreset> devicePresetFiles (tracktion::Plugin& plugin,
                                                     const std::vector<juce::File>& presetRoots)
{
    std::vector<schema::DevicePreset> presets;
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    auto* instance = hostedInstance (plugin);
    if (external == nullptr || instance == nullptr)
        return presets;

    // Collect the candidates first (cheap), and read the class ids only of files not seen yet.
    std::vector<juce::File> candidates;
    for (const auto& root : presetRoots)
    {
        const auto folder = pluginPresetFolder (root, external->desc);
        if (!folder.isDirectory())
            continue;
        // noCycles: JUCE's default (FollowSymlinks::yes) may never finish on a symlink loop.
        for (const auto& file :
             folder.findChildFiles (juce::File::findFiles, true, "*.vstpreset", juce::File::FollowSymlinks::noCycles))
            candidates.push_back (file);
    }
    if (candidates.empty())
        return presets;
    std::sort (candidates.begin(), candidates.end(),
               [] (const juce::File& a, const juce::File& b) { return a.getFullPathName() < b.getFullPathName(); });

    const auto classId = pluginClassId (*instance);
    if (!classId)
        return presets;

    // A file reached under several paths (symlinks, overlapping roots) is listed once, under its first path.
    std::set<std::string> seen;
    for (const auto& file : candidates)
    {
        if (!seen.insert (canonicalPath (file)).second || fileClassId (file) != classId)
            continue;
        schema::DevicePreset preset;
        preset.id = filePrefix + file.getFullPathName().toStdString();
        preset.name = file.getFileNameWithoutExtension().toStdString();
        preset.kind = schema::DevicePresetKind::file;
        preset.path = file.getFullPathName().toStdString();
        presets.push_back (std::move (preset));
    }
    return presets;
}

std::vector<schema::DevicePreset> devicePresets (tracktion::Plugin& plugin, const std::vector<juce::File>& presetRoots)
{
    auto presets = deviceProgramPresets (plugin);
    auto files = devicePresetFiles (plugin, presetRoots);
    presets.insert (presets.end(), std::make_move_iterator (files.begin()), std::make_move_iterator (files.end()));
    return presets;
}

bool isInDevicePresetFolders (tracktion::Plugin& plugin, const std::vector<juce::File>& presetRoots,
                              const juce::File& file)
{
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    if (external == nullptr || hostedInstance (plugin) == nullptr)
        return false;
    return std::any_of (presetRoots.begin(), presetRoots.end(), [&] (const juce::File& root)
                        { return file.isAChildOf (pluginPresetFolder (root, external->desc)); });
}

bool loadDevicePreset (tracktion::Plugin& plugin, const schema::DevicePreset& preset)
{
    if (const auto* type = builtinDeviceTypeOf (plugin))
        return loadBuiltinPreset (plugin, *type, preset);
    auto* instance = hostedInstance (plugin);
    if (instance == nullptr)
        return false;

    // Automation must not change the plugin again between loading the preset and reading its state.
    const PlayedValuesHold hold (plugin);
    auto commandValuesBefore = automatedCommandValues (plugin);
    const auto before = captureState (*instance);
    if (preset.kind == schema::DevicePresetKind::program)
    {
        const auto index = programIndex (preset);
        if (index < 0 || index >= instance->getNumPrograms())
            return false;
        // Load the program even if it is the current one (its parameters may have been changed since).
        instance->setCurrentProgram (index);
    }
    else
    {
        juce::MemoryBlock data;
        if (!preset.path || !juce::File (juce::String::fromUTF8 (preset.path->c_str())).loadFileAsData (data))
            return false;
        Vst3PresetVisitor visitor;
        visitor.presetToSet = &data;
        instance->suspendProcessing (true);
        instance->getExtensions (visitor);
        instance->suspendProcessing (false);
        if (!visitor.applied)
        {
            applyState (*instance, before); // a partial load must not stay behind
            return false;
        }
    }
    auto after = captureState (*instance);

    // The action applies `after` again: that also makes JUCE re-read the parameter values a preset file changed.
    auto& edit = plugin.edit;
    // The UndoManager takes ownership and performs the action.
    edit.getUndoManager().perform (std::make_unique<PresetLoadAction> (edit, plugin.itemID.toString(), before,
                                                                       std::move (commandValuesBefore),
                                                                       std::move (after))
                                       .release());
    return true;
}

namespace detail
{
std::optional<std::string> vstPresetClassId (const void* data, size_t size)
{
    if (data == nullptr || size < headerSize)
        return std::nullopt;
    const auto* bytes = static_cast<const char*> (data);
    if (std::memcmp (bytes, "VST3", 4) != 0)
        return std::nullopt;
    std::string classId (bytes + classIdOffset, classIdLength);
    for (const auto c : classId)
        if (!juce::CharacterFunctions::isLetterOrDigit (static_cast<juce::juce_wchar> (c)))
            return std::nullopt;
    return classId;
}
} // namespace detail
} // namespace vibe::model
