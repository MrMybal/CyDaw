#include "AssistantOperations.h"

#include <cydaw/engine/EffectCatalogue.h>

#include <algorithm>

namespace cydaw::v2 {
namespace {

using cymcp::Json;

const Json& legacyCatalogue()
{
    static const auto catalogue = [] {
        static constexpr std::string_view chunks[] = {
#include "AssistantLegacyCatalogue.inc"
        };
        std::string data;
        for (const auto chunk : chunks)
            data += chunk;
        return cymcp::parse_json(data);
    }();
    return catalogue;
}

Json object(Json properties = Json::object(), Json required = Json::array())
{
    return {{"type", "object"}, {"properties", std::move(properties)},
            {"required", std::move(required)}, {"additionalProperties", false}};
}

Json type(const char* value) { return {{"type", value}}; }

Json number(const char* kind, double from, double to)
{
    return {{"type", kind}, {"minimum", from}, {"maximum", to}};
}

Json choices(std::initializer_list<const char*> values)
{
    return {{"type", "string"}, {"enum", values}};
}

Json arrayOf(Json item) { return {{"type", "array"}, {"items", std::move(item)}}; }

const Json nameField = {{"type", "string"}, {"minLength", 1}, {"maxLength", 120}};
const Json trackIdField = {{"type", "string"}, {"minLength", 1}, {"maxLength", 20}};
const Json trackField = number("integer", 0, 1'000'000);
const Json timeField = number("number", 0, 86400);
const Json pageProperties = {{"offset", trackField}, {"limit", number("integer", 1, 50)}};

Json pageOf(const char* field, Json item)
{
    return object({{field, arrayOf(std::move(item))}, {"total", type("integer")},
                   {"nextOffset", {{"type", {"integer", "null"}}}}}, {field, "total", "nextOffset"});
}

Json factoryEffects(const Json& args)
{
    auto items = Json::array();
    const auto offset = args.value("offset", std::size_t{});
    const auto limit = args.value("limit", std::size_t{20});
    const auto query = args.value("typeKeyContains", std::string{});
    std::size_t total = 0;
    for (const auto& effect : engine::effectCatalogue) {
        if (effect.typeKey.find(query) == std::string_view::npos)
            continue;
        if (total++ < offset || items.size() == limit)
            continue;
        items.push_back({{"key", effect.typeKey}, {"name", effect.displayName}, {"category", effect.categoryKey},
                         {"midi", effect.midi}, {"modulator", effect.control}});
    }
    const auto end = offset + items.size();
    return {{"effects", std::move(items)}, {"total", total}, {"nextOffset", end < total ? Json(end) : Json(nullptr)}};
}

} // namespace

std::string assistantToolName(const std::string& name)
{
    if (name.find('.') != std::string::npos) return name;
    if (name == "dj" || name == "foundry" || name == "cinema" || name == "workshop")
        return name + ".control";
    const auto category = [&]() -> const char* {
        if (name == "list_factory_effects") return "catalog";
        if (name == "save_project_copy" || name == "set_master_gain") return "session";
        if (name == "session_status" || name == "set_tempo" || name == "transport" || name == "set_loop" || name == "app_mode") return "session";
        if (name == "undo" || name == "redo") return "history";
        if (name == "render_arrangement" || name == "render_status" || name == "cancel_render") return "render";
        if (name == "add_midi_clip" || name == "add_midi_clips" || name == "add_notes" || name == "list_notes") return "clips";
        if (name == "list_automation" || name == "add_automation") return "automation";
        if (name == "list_tracks" || name == "add_midi_track" || name == "add_bus_track" || name == "set_track_mix") return "tracks";
        if (name == "routing" || name == "sidechain") return "routing";
        if (name == "modulator" || name == "modulate" || name == "remove_modulation" || name == "track_modulation") return "modulation";
        if (name.find("node") != std::string::npos || name == "connect" || name == "disconnect" || name == "expose_parameter" || name == "add_comment" || name == "remove_comment" || name == "graph_edit") return "graph";
        return "devices";
    }();
    return std::string(category) + "." + name;
}

bool assistantReadOnly(const std::string& tool, const Json& arguments)
{
    if (!arguments.is_object())
        return false;
    if (tool == "list_factory_effects" || tool == "session_status" || tool == "list_tracks")
        return true;
    const auto& catalogue = legacyCatalogue();
    const auto spec = catalogue.find(tool);
    if (spec == catalogue.end())
        return false;
    if (spec->at("readOnly").get<bool>())
        return true;
    const auto field = arguments.find("action");
    if (field != arguments.end() && !field->is_string())
        return false;
    const auto& action = field == arguments.end() ? spec->at("defaultAction") : *field;
    if (tool == "workshop" && action == "programs" && arguments.contains("op") && arguments.at("op") != "list")
        return false;
    const auto& reads = spec->at("reads");
    const auto allowed = reads.find(action.get_ref<const std::string&>());
    if (allowed == reads.end())
        return false;
    for (auto entry = arguments.begin(); entry != arguments.end(); ++entry)
        if (entry.key() != "action" && !(entry.key() == "show" && entry.value() == false)
            && std::find(allowed->begin(), allowed->end(), Json(entry.key())) == allowed->end())
            return false;
    return true;
}

std::shared_ptr<cymcp::Registry> makeAssistantRegistry(AssistantDispatch dispatch,
                                                     std::shared_ptr<std::atomic_bool> editGate,
                                                     cymcp::LocalAccessProfile profile)
{
    const auto access = cymcp::local_access_settings(profile);
    auto legacyNames = std::make_shared<std::map<std::string, std::string>>();
    auto policy = access.control_operations ? cymcp::Policy(
        [editGate, legacyNames](const cymcp::CallContext&, const std::string& name, const Json& arguments) {
            const auto legacy = legacyNames->find(name);
            return (legacy != legacyNames->end() && assistantReadOnly(legacy->second, arguments)) || (editGate && editGate->load())
                ? cymcp::Decision::allow : cymcp::Decision::deny;
        }) : cymcp::Policy::allow_all();
    auto registry = std::make_shared<cymcp::Registry>(std::move(policy));
    const auto add = [&](std::string name, const char* description, Json input, Json output,
                         bool readOnly = true, bool offline = false) {
        const auto canonical = assistantToolName(name);
        legacyNames->emplace(canonical, name);
        registry->add({canonical, description, std::move(input), std::move(output), readOnly,
                       [dispatch, name, offline](const Json& arguments, const cymcp::CallContext& context) {
                           context.cancellation.check();
                           if (offline)
                               return factoryEffects(arguments);
                           if (!dispatch)
                               throw cymcp::Error("InstanceRequired", "Connect to a running CyDaw session");
                           return dispatch(name, arguments, context);
                       }});
    };

    auto effects = pageProperties;
    effects["typeKeyContains"] = {{"type", "string"}, {"maxLength", 80}};
    add("list_factory_effects", "Browse the native effect catalogue before choosing an effect. Filter by the stable type key or page with nextOffset.",
        object(effects), pageOf("effects", object({{"key", type("string")}, {"name", type("string")},
            {"category", type("string")}, {"midi", type("boolean")}, {"modulator", type("boolean")}},
            {"key", "name", "category", "midi", "modulator"})), true, true);
    add("session_status", "Read the active project, tempo in BPM, position and lengthSeconds, loop and unsaved state. Wait for opening=false before editing. Then use tracks.list_tracks.",
        object(), object({{"project", type("string")}, {"dirty", type("boolean")}, {"opening", type("boolean")},
            {"tempo", type("number")}, {"playing", type("boolean")}, {"position", type("number")},
            {"tracks", type("integer")}, {"loopEnabled", type("boolean")}, {"lengthSeconds", type("number")},
            {"masterGainDb", type("number")}, {"masterMuted", type("boolean")}},
            {"project", "dirty", "opening", "tempo", "playing", "position", "tracks", "loopEnabled"}));
    add("list_tracks", "List tracks and mixer settings. Page via nextOffset. Pass trackId as a string to trackId fields, or use track='track-id:<trackId>' in graph, note, automation and render tools. Legacy track indices can differ.",
        object(pageProperties), pageOf("tracks", object({{"index", type("integer")}, {"trackId", trackIdField}, {"name", type("string")},
            {"kind", choices({"audio", "midi", "bus"})}, {"gainDb", type("number")}, {"pan", type("number")},
            {"muted", type("boolean")}, {"solo", type("boolean")}},
            {"index", "trackId", "name", "kind", "gainDb", "pan", "muted", "solo"})));
    add("set_tempo", "Set the session tempo in BPM and optionally its meter. MIDI clips use quarter-note beats, while automation, transport and renders use seconds.",
        object({{"bpm", number("number", 20, 300)}, {"numerator", number("integer", 1, 32)},
                {"denominator", {{"type", "integer"}, {"enum", {1, 2, 4, 8, 16, 32}}}}}, {"bpm"}),
        object({{"tempo", type("number")}, {"numerator", type("integer")}, {"denominator", type("integer")}},
               {"tempo", "numerator", "denominator"}), false);
    add("set_master_gain", "Set the project master fader in dB and optionally mute it. Affects playback and offline masters. Check session_status first. This does not control the computer volume.",
        object({{"gainDb", number("number", -60, 12)}, {"muted", type("boolean")}}, {"gainDb"}),
        object({{"masterGainDb", type("number")}, {"masterMuted", type("boolean")}}, {"masterGainDb", "masterMuted"}), false);
    add("transport", "Play, stop, rewind or seek in the active session. Position is in seconds. Transport control is unavailable during recording.",
        object({{"action", choices({"play", "stop", "rewind", "seek"})}, {"position", timeField}}, {"action"}),
        object({{"playing", type("boolean")}, {"position", type("number")}}, {"playing", "position"}), false);
    add("set_loop", "Set the loop range in seconds and enable or disable looping in the active session.",
        object({{"start", timeField}, {"end", timeField}, {"enabled", type("boolean")}}, {"start", "end", "enabled"}),
        object({{"start", type("number")}, {"end", type("number")}, {"enabled", type("boolean")}},
               {"start", "end", "enabled"}), false);
    add("add_midi_track", "Create a MIDI track. Supply an instrument for audible notes. Use the returned trackId with clips.add_midi_clip or track='track-id:<trackId>' with clips.add_midi_clips. Save separately.",
        object({{"name", nameField}, {"instrument", choices({"prism-instrument", "ambre-instrument", "kick-instrument",
            "quartz-instrument", "nebuleuse-instrument", "jade-instrument", "batterie-instrument"})}}, {"name"}),
        object({{"trackId", trackIdField}, {"name", type("string")}}, {"trackId", "name"}), false);
    add("add_bus_track", "Create a named bus in the open project for effects and routing.", object({{"name", nameField}}, {"name"}),
        object({{"trackId", trackIdField}, {"name", type("string")}}, {"trackId", "name"}), false);
    add("set_track_mix", "Set volume, pan, mute and solo for a track by its trackId from list_tracks. Only the supplied settings change.",
        object({{"trackId", trackIdField}, {"gainDb", number("number", -60, 12)}, {"pan", number("number", -1, 1)},
                {"muted", type("boolean")}, {"solo", type("boolean")}}, {"trackId"}),
        object({{"gainDb", type("number")}, {"pan", type("number")}, {"muted", type("boolean")}, {"solo", type("boolean")}},
               {"gainDb", "pan", "muted", "solo"}), false);
    add("add_midi_clip", "Create one empty MIDI clip. startBeats is absolute in the arrangement (quarter note = 1). Pass the returned clipId to clips.add_notes. Use clips.add_midi_clips for a score with notes.",
        object({{"trackId", trackIdField}, {"name", nameField}, {"startBeats", number("number", 0, 100000)},
                {"lengthBeats", number("number", 0.25, 10000)}}, {"trackId", "name", "startBeats", "lengthBeats"}),
        object({{"clipId", type("string")}}, {"clipId"}), false);
    const auto undoInput = object({{"scope", choices({"arrangement", "midi", "graph"})}}, {"scope"});
    const auto undoOutput = object({{"done", type("boolean")}}, {"done"});
    add("undo", "Undo the last action in the selected CyDaw edit history, which may include user edits.", undoInput, undoOutput, false);
    add("redo", "Redo the last undone action in the selected CyDaw edit history.", undoInput, undoOutput, false);
    for (const auto& [name, spec] : legacyCatalogue().items()) {
        const auto& description = spec.at("description").get_ref<const std::string&>();
        add(name, description.c_str(), spec.at("input"), spec.at("output"), spec.at("readOnly").get<bool>());
    }
    return registry;
}

} // namespace cydaw::v2
