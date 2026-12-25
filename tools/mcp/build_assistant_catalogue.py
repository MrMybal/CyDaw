"""Embed selected legacy MCP schemas in the assistant and console client."""
import argparse
import json
from pathlib import Path
import runpy


READ = ("get_track_graph", "describe_node", "describe_node_type", "list_devices",
        "list_parameters", "list_my_devices", "voice_live", "instrument_choices",
        "render_status", "list_notes", "list_automation", "sampler_status")
EDIT = ("add_node", "connect", "disconnect", "set_node", "set_node_parameter", "graph_edit",
        "expose_parameter", "add_comment", "remove_comment", "insert_device",
        "remove_device", "move_device", "create_device", "insert_my_device",
        "modulate", "remove_modulation", "device_window", "value_list", "sidechain", "cab_impulse",
        "render_arrangement", "cancel_render", "add_midi_clips", "add_notes", "add_automation", "set_parameter",
        "save_project_copy", "new_sampler")

FOUNDRY = ("status open new close import add_track remove_track track clip select cursor edit process "
           "undo redo save save_session export play stop marker stats send_to_studio midi_clip notes "
           "automation reverse_clip").split()
ACTIONS = {
    "dj": ("status load eject play cue seek tempo bend sync keylock master hotcue loop loop_move "
           "loop_resize beatjump grid channel mixer record folders analyse tracks").split(),
    "foundry": FOUNDRY,
    "cinema": FOUNDRY + "video video_audio group add_subtrack assign view container processing".split(),
    "workshop": ("status new open open_track link unlink channels save close enter leave info "
                 "vst3_check vst3_export clap_export lv2_export plugin_export plugin_export_batch device_export "
                 "vst3_status vst3_cancel tab close_tab simulate note programs runtime_state presentation "
                 "instrument_interface port_exposure promote_value remove_boundary").split(),
    "container": "insert add_device move add_branch remove_branch remove rename show instrument list".split(),
    "modulator": "add set modulate unmodulate remove arm column list".split(),
    "rack": "list add instrument mix sample remove open close".split(),
}

# Optional parameters on read actions are listed explicitly. For example, a
# legacy status call can also switch workspace (show) or select a tab.
READ_ARGS = {
    "app_mode": {"": []},
    "dj": {"status": [], "tracks": ["query", "offset", "limit"]},
    "foundry": {"status": [], "stats": []},
    "cinema": {"status": [], "stats": []},
    "workshop": {"status": [], "vst3_check": [], "vst3_status": ["logLines"],
                 "runtime_state": [], "presentation": [], "programs": ["op", "runtime"]},
    "container": {"list": ["track"]},
    "modulator": {"list": ["track", "nodeId"]},
    "rack": {"list": ["track"]},
    "graph_edit": {"status": ["track", "graph"], "probes": ["track", "graph"], "states": ["track", "graph"],
                   "find": ["track", "graph", "text"], "functions": ["track"],
                   "palette": ["track", "graph", "text", "kind", "into"]},
    "routing": {"": ["track"]},
    "track_modulation": {"": ["track"]},
    "presets": {"list": ["track", "nodeId", "plugin", "pad"]},
}
DEFAULT_ACTION = {"dj": "status", "foundry": "status", "cinema": "status",
                  "workshop": "status", "rack": "list", "graph_edit": "status"}


def fields(kind, names):
    return {name: {"type": kind} for name in names.split()}


def extend(name, props):
    if name == "new_sampler":
        props["files"] = {"type": "array", "minItems": 1, "maxItems": 64,
                          "items": {"type": "string", "minLength": 1},
                          "description": "Absolute WAV, AIFF or FLAC paths inside the allowed media folder."}
    if name == "sampler_status":
        props["wait"] = {"type": "number", "minimum": 0, "maximum": 2,
                         "description": "Optional maximum seconds to wait for decoding. Prefer polling."}
    if name in ("foundry", "cinema"):
        props.update(fields("number", "pan fadeIn fadeOut length offset"))
        props.update(fields("boolean", "delete mute solo"))
        props.update(fields("string", "type binding key"))
        props.update(fields("integer", "inputId"))
        props.setdefault("notes", {"type": "array", "items": {"type": "object"}})
        props.setdefault("lanes", {"type": "array", "items": {"type": "object"}})
        props.setdefault("value", {"type": "number"})
        props["track"] = {"type": ["integer", "string"], "description":
                          "Local track index in this session. Some import operations use -1 to create a track."}
    if name == "cinema":
        props.update(fields("number", "zoom"))
        props.update(fields("boolean", "filmstrip fit resetLayout"))
        props["seconds"] = {"type": ["boolean", "number"], "description":
                            "True for time values in seconds, or the visible duration for action view."}
        # Cinema's processing action hosts an existing effects rack. Expose
        # the fields for its routing and device controls, not arbitrary code.
        props.update(fields("string", "select testFile"))
        props.update(fields("boolean", "reload"))
        props["nodeId"] = {"type": "integer"}
    if name == "dj":
        props.update(fields("number", "trimDb high mid low filter resonance fader curve masterDb cueMix"))
        props.update(fields("boolean", "killHigh killMid killLow cue split quantize autoGain limiter scan"))
        props["side"] = {"type": ["string", "integer"]}
        props["decks"] = {"type": "integer", "enum": [2, 4]}
        props["effect"] = {"type": "object", "properties": {
            **fields("string", "kind"), **fields("boolean", "on"),
            **fields("number", "mix first second")}, "additionalProperties": False}
    if name in ("dj", "list_devices", "list_my_devices", "instrument_choices"):
        props.update({"offset": {"type": "integer", "minimum": 0, "maximum": 1000000},
                      "limit": {"type": "integer", "minimum": 1, "maximum": 200}})
    if name == "workshop":
        props["logLines"] = {"type": "integer", "minimum": 1, "maximum": 400}
        props.update(fields("string", "op newName type binding"))
        props.update(fields("boolean", "runtime defaults compact exposed"))
        props["panel"]["type"] = ["boolean", "string"]
        props["portId"] = {"type": "integer"}
        props["mode"] = {"type": "string", "enum": ["input", "variable"]}
        props.pop("sourceRoot", None)


def output_schema(name):
    props = {}
    if name in ("render_arrangement", "render_status", "cancel_render"):
        props = {**fields("string", "jobId sourceJobId path format error"), **fields("boolean", "stems"),
                 **fields("number", "progress durationSeconds integratedLufs truePeakDbtp stereoCorrelation"),
                 **fields("integer", "frames sampleRate bitsPerSample"),
                 "state": {"type": "string", "enum": ["queued", "running", "cancelling", "publishing", "completed", "cancelled", "failed"]},
                 "ranges": {"type": "array", "items": {"type": "object", "properties": fields("number", "from to")}},
                 "files": {"type": "array", "items": {"type": "object", "properties": {**fields("string", "path"), **fields("integer", "channels")}}}}
    elif name == "save_project_copy":
        props = fields("string", "path")
    elif name == "new_sampler":
        props = {**fields("string", "track trackId description"), **fields("integer", "nodeId")}
    elif name == "sampler_status":
        props = {**fields("integer", "zones ready failed deferred missingFiles"), **fields("boolean", "playable")}
    elif name == "add_midi_clips":
        props = {"clipIds": {"type": "array", "items": {"type": "string"}}, **fields("integer", "notesAdded")}
    elif name == "add_notes":
        props = {**fields("string", "clip clipId"), **fields("integer", "added notesInClip")}
    elif name == "list_notes":
        props = {"track": {"type": "string"}, "clips": {"type": "array", "items": {"type": "object"}}}
    elif name in ("cinema", "foundry"):
        props = {**fields("integer", "current"), **fields("number", "position"),
                 **fields("boolean", "playing"), "tabs": {"type": "array", "items": {"type": "object"}}}
    elif name in ("dj", "workshop", "get_track_graph"):
        array = {"dj": "decks", "workshop": "tabs", "get_track_graph": "nodes"}[name]
        props[array] = {"type": "array", "items": {"type": "object"}}
    return {"type": "object", "properties": props}


def catalogue(legacy):
    selected = dict.fromkeys((*READ, *EDIT, *READ_ARGS))
    legacy = {entry["name"]: entry for entry in legacy}
    result = {}
    for name in selected:
        tool = legacy[name]
        schema = tool["inputSchema"]
        props = schema.setdefault("properties", {})
        if name == "cinema":
            # Cinema delegates editing, marker and processing actions to Foundry.
            for key, value in legacy["foundry"]["inputSchema"]["properties"].items():
                props.setdefault(key, value)
        extend(name, props)
        if name in ACTIONS:
            props["action"]["enum"] = ACTIONS[name]
        # Keep documented legacy parameters and fail closed on unregistered fields.
        schema["additionalProperties"] = False
        if name not in ("foundry", "cinema") and "track" in props and isinstance(props["track"].get("type"), list):
            description = props["track"].get("description", "")
            props["track"] = dict(props["track"], description=description +
                                  ' Use "track-id:<trackId>" for the stable identifier from list_tracks.')
        if "graph" in props:
            props["graph"]["enum"] = ["modulation"]
        result[name] = {
            "description": tool["description"], "input": schema, "output": output_schema(name),
            "readOnly": name in READ, "reads": READ_ARGS.get(name, {}),
            "defaultAction": DEFAULT_ACTION.get(name, ""),
        }
        if name == "new_sampler":
            result[name]["description"] = (
                "Resample a completed WAV or map local audio to a new MIDI sampler track. "
                "Use pitch names like C4.wav for root keys. Keep source files available. "
                "Check sampler_status and list_parameters before enabling granular playback with sampler.grains.")
        if name == "sampler_status":
            result[name]["description"] = (
                "Check decoded sampler zones before rendering. Inspect ready, failed and missingFiles. "
                "Deferred zones load on demand. Check failures even when playable is true.")
        if name == "list_parameters":
            result[name]["description"] = (
                "Read published keys, values, units and bounds from this track before set_parameter or add_automation. "
                "Use the full returned key including the node ID. Sampler grainPosition uses 0..1, grainSize uses ms.")
        if name == "add_automation":
            result[name]["description"] = (
                "Add automation to one lane. Use absolute time in seconds. Track gain points require valueDb. "
                "Device points require the published key from list_parameters and value in its units. "
                "For a hosted audio plug-in use plugin, parameter and normalized value. "
                "Read list_automation before using clear=true to replace the entire lane.")
        if name == "list_automation":
            result[name]["description"] = (
                "Read the gain lane or pass a published parameter key for device automation. "
                "The list contains points with absolute time in seconds and valueDb or value.")
        if name == "workshop":
            result[name]["description"] += (
                " Programs: action programs with op list, add, load, remove or rename. "
                "Presentation reads the interface; instrument_interface adds native controls. "
                "Use port_exposure, promote_value or remove_boundary for public graph ports.")
    return result


def main():
    args = argparse.ArgumentParser()
    args.add_argument("--legacy", type=Path, required=True)
    args.add_argument("--output", type=Path, required=True)
    options = args.parse_args()
    data = json.dumps(catalogue(runpy.run_path(str(options.legacy))["TOOLS"]),
                      ensure_ascii=True, separators=(",", ":"))
    # The only closing token of this delimiter cannot occur in the JSON.
    assert ')CYTOOLS"' not in data
    options.output.parent.mkdir(parents=True, exist_ok=True)
    chunks = (data[i:i + 4096] for i in range(0, len(data), 4096))
    options.output.write_text("".join('R"CYTOOLS(' + chunk + ')CYTOOLS",\n' for chunk in chunks), encoding="ascii")


if __name__ == "__main__":
    main()
