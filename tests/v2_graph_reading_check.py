"""The graph editor, read and reused: probes, functions, finding, names, tidying.

    python tests/v2_graph_reading_check.py --exe "<CyDAW 2.exe>" [--port 48110]

A hidden session on a loopback card (no speaker), with a library of its own.

* Probes: a sound, the notes and a value read where they are watched while the
  track plays, inside a function too; nothing read once they are gone.
* Functions: made from cards, used on two tracks, changed in one place and
  followed in the other in one undo step; one made its own no longer follows;
  the library's copy updated, taken back, forgotten.
* The hand: Ctrl+F finds and frames, the palette answers to initials from the
  keyboard alone, a cable is told by a name, a value typed on a bare input, P
  watches the socket pointed at.
* Tidying lays no card over another, in one step; what a graph takes and gives
  is added, named, put in order.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import v2_graph_live_check as live
from control_port import free_port
from v2_graph_live_check import card, check, do, edit, failures, graph, need, request, spots as drawn_spots
from v2_transport_check import read_wav


def spots() -> dict[str, dict]:
    """What is drawn now (recording afresh: what left the screen is forgotten)."""
    need("ui_spots", record=False)
    need("ui_spots", record=True)
    return drawn_spots()


def wait(frames: int) -> None:
    do({"type": "wait", "frames": frames})


def keys(*names: str) -> None:
    *hold, last = names
    do(*[{"type": "key", "key": key, "down": True} for key in hold], {"type": "key", "key": last}, {"type": "wait", "frames": 2},
       *[{"type": "key", "key": key, "down": False} for key in reversed(hold)])


def whole_graph(bare: float = 860) -> None:
    """The canvas clicked where it is bare, then F: every card in sight."""
    do({"type": "move", "x": 300, "y": bare}, {"type": "wait", "frames": 2}, {"type": "down"}, {"type": "wait", "frames": 1}, {"type": "up"},
       {"type": "wait", "frames": 2}, {"type": "key", "key": "f"}, {"type": "wait", "frames": 20})


def spot(prefix: str) -> dict:
    return next(value for key, value in sorted(spots().items()) if key.startswith(prefix))


def port_of(track: str, node: int, kind: int, output: bool) -> int:
    for cable in graph(track)[1]:
        if cable["kind"] == kind and cable["source" if output else "destination"] == node:
            return cable["sourcePort" if output else "destinationPort"]
    raise RuntimeError(f"no cable of kind {kind} on {node}")


def socket_of(track: str, node: int, kind: str, taken: bool) -> dict:
    return next(port for port in need("describe_node", track=track, nodeId=node)["ports"]
                if port["type"] == kind and port["input"] == taken)


# ---- Probes ----------------------------------------------------------------------------------------


def read_until(track: str, wanted, seconds: float = 6.0) -> list[dict]:
    end = time.monotonic() + seconds
    while True:
        probes = edit(track, "probes")["probes"]
        if wanted(probes) or time.monotonic() > end:
            return probes
        time.sleep(0.1)


def state(probe: dict) -> str:
    return probe.get("reading", {}).get("state", "none")


def probes() -> None:
    need("new_project")
    track = need("add_midi_track", name="Watched", instrument="poly-synth")["name"]
    need("insert_device", track=track, key="gain")
    need("add_midi_clip", track=track, name="held", start=0, length=32)
    need("add_notes", track=track, clip="held", notes=[{"note": 45 + step % 3, "start": step, "length": 0.9, "velocity": 0.8}
                                                      for step in range(32)])
    nodes, _ = graph(track)
    gain = card(track, "gain")
    notes = next(node["id"] for node in nodes if node["type"] == "midi-input")
    lfo = need("add_node", track=track, key="lfo-core", x=0.1, y=0.8)["id"]
    knob = socket_of(track, gain, "value", True)["id"]
    out = socket_of(track, lfo, "value", False)["id"]
    need("connect", track=track, source=lfo, destination=gain, sourcePort=out, destinationPort=knob)
    need("workshop", action="open_track", track=track)
    sound = port_of(track, gain, 0, True)
    edit(track, "probe", nodeId=gain, port=sound)
    edit(track, "probe", nodeId=lfo, port=out)
    edit(track, "probe", nodeId=notes, port=port_of(track, notes, 1, True))
    wait(4)
    watched = edit(track, "probes")["probes"]
    check(len(watched) == 3 and all(state(probe) != "live" or probe["nodeId"] == lfo for probe in watched), "three sockets watched, nothing plays yet")
    need("transport", position=0, action="play")

    def told(node: int, probes: list[dict]) -> dict:
        return next((probe.get("reading", {}) for probe in probes if probe["nodeId"] == node), {})

    read = read_until(track, lambda all_: told(gain, all_).get("leftDb", -200) > -60 and len(told(notes, all_).get("events", [])) > 2
                      and len(told(lfo, all_).get("history", [])) > 30)
    check(told(gain, read).get("state") == "live" and told(gain, read)["leftDb"] > -60 and told(gain, read)["wavePoints"] > 0,
          f"the sound's level and its wave ({told(gain, read).get('leftDb')} dB)")
    history = told(lfo, read).get("history", [])
    check(bool(history) and max(history) - min(history) > 0.05, f"a value and its last seconds ({len(history)} points)")
    check(any("A" in event for event in told(notes, read).get("events", [])), f"the last notes ({told(notes, read).get('events')})")
    need("ui_spots", record=True)
    whole_graph(780)
    tops = [value["y"] - value["height"] / 2 for key, value in spots().items() if key.startswith("probe:")]
    check(len(tops) == 3 and min(tops) > 145, f"all three framed with the cards ({len(tops)})")
    if shot := os.environ.get("CYDAW_GRAPH_SHOTS"):
        need("snapshot", path=str(Path(shot) / "probes.png"))
    before = len(edit(track, "probes")["probes"])
    edit(track, "probe", nodeId=lfo, port=out, on=False)
    need("undo")
    check(len(edit(track, "probes")["probes"]) == before, "a probe taken away comes back in one step")
    need("transport", action="stop")
    check(all(state(probe) != "live" for probe in read_until(track, lambda all_: told(gain, all_).get("state") != "live") if probe["nodeId"] == gain),
          "stopped, the sound is still")
    check(not request({"cmd": "graph_edit", "track": track, "action": "probe", "nodeId": gain, "port": 987_654})["ok"], "no such socket to watch")


# ---- Functions -------------------------------------------------------------------------------------


def level(work: Path, name: str) -> float:
    out = work / f"{name}.wav"
    out.unlink(missing_ok=True)
    need("render_arrangement", path=str(out), to=1.0)
    _, _, samples = read_wav(out)
    half = samples[len(samples) // 2:]
    return math.sqrt(sum(value * value for value in half) / max(1, len(half)))


def functions(work: Path) -> None:
    import struct
    import wave
    need("new_project")
    source = work / "tone.wav"
    with wave.open(str(source), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(48_000)
        out.writeframes(b"".join(struct.pack("<h", int(9_000 * math.sin(2 * math.pi * 220 * i / 48_000))) for i in range(96_000)))
    one = need("add_audio_track", file=str(source))["name"]
    shutil.copy2(source, work / "second.wav")
    two = need("add_audio_track", file=str(work / "second.wav"))["name"]
    need("insert_device", track=one, key="gain")
    need("insert_device", track=one, key="drive")
    whole = level(work, "before")
    cards = [card(one, "gain"), card(one, "drive")]
    made = edit(one, "function_create", nodeIds=cards, name="Warm Stage")
    key = made["key"]
    check(abs(level(work, "made") - whole) < 1e-4, "cards made a function sound the same")
    known = edit(one, "functions")["functions"]
    check(len(known) == 1 and known[0]["name"] == "Warm Stage" and known[0]["inLibrary"] and known[0]["uses"] == 1, "kept in the library")
    cable = next(cable for cable in graph(two)[1] if cable["kind"] == 0)
    used = edit(two, "function_insert", name="warm stage")["nodeId"]
    edit(two, "splice", nodeId=used, source=cable["source"], destination=cable["destination"])
    check(edit(one, "functions")["functions"][0]["uses"] == 2, "used on another track")
    both = level(work, "both")

    # Changed where it is open: every use follows.
    need("workshop", action="open_track", track=one, nodeId=made["nodeId"])
    wait(3)
    check(edit("workshop", "functions")["open"] == key, "opened in place")
    if shot := os.environ.get("CYDAW_GRAPH_SHOTS"):
        need("snapshot", path=str(Path(shot) / "function.png"))
    inside = card("workshop", "gain")
    need("set_node_parameter", track="workshop", nodeId=inside, parameter="gain.db", value=-24)
    lower = level(work, "lower")
    # (Drive after the gain: less than 24 dB.)
    check(lower < both * 0.5, f"changed inside, both tracks change ({both:.4f}, {lower:.4f})")
    check(edit(one, "functions")["functions"][0]["differs"], "the library keeps its own until it is told")
    need("undo")
    wait(5)
    check(abs(level(work, "undone") - both) < 1e-3, "one step back, both as before")
    need("redo")
    wait(5)
    check(abs(level(work, "redone") - lower) < 1e-3, "and again")
    edit("workshop", "function_take", key=key)
    wait(5)
    check(abs(level(work, "taken") - both) < 1e-3, "the library's taken back, everywhere")
    # Undone while it is still being turned: what is open is read again too.
    need("set_node_parameter", track="workshop", nodeId=card("workshop", "gain"), parameter="gain.db", value=-24)
    need("undo")
    wait(30)
    shown = next(item["value"] for node in graph("workshop")[0] if node["type"] == "gain" for item in node["parameters"])
    check(shown == 0 and abs(level(work, "at-once") - both) < 1e-3, f"undone at once, here and in the workshop ({shown})")

    # This one its own.
    edit(two, "function_own", nodeId=used)
    wait(3)
    check(edit(one, "functions")["functions"][0]["uses"] == 1, "one use made its own")
    need("set_node_parameter", track="workshop", nodeId=card("workshop", "gain"), parameter="gain.db", value=-60)
    wait(30)
    alone = level(work, "alone")
    check(both * 0.3 < alone < both * 0.7, f"it no longer follows ({both:.4f}, {alone:.4f})")
    edit("workshop", "function_save", key=key)
    check(not edit(one, "functions")["functions"][0]["differs"], "the library updated")

    # Not in itself.
    check(not request({"cmd": "graph_edit", "track": "workshop", "action": "function_insert", "key": key})["ok"], "never inside itself")

    # Kept with the project, whatever the library holds.
    path = work / "project" / "functions.cydaw"
    need("save_project", path=str(path))
    edit(one, "function_forget", key=key)
    need("new_project")
    check(not need("graph_edit", track=need("add_audio_track", file=str(source))["name"], action="functions")["functions"], "out of the library")
    need("open_project", path=str(path))
    check(abs(level(work, "opened") - alone) < 1e-3, "the project opens and sounds the same without it")


# ---- What a graph takes and gives --------------------------------------------------------------------


def sockets() -> None:
    need("new_project")
    need("workshop", action="new", name="Sockets")
    track = "workshop"
    first = edit(track, "add_socket", kind="value", input=True, title="Depth")["nodeId"]
    second = edit(track, "add_socket", kind="value", input=True, title="Speed")["nodeId"]
    heights = sorted(item["y"] for item in edit(track, "status")["cards"] if item["id"] in (first, second))
    check(heights[1] - heights[0] > 0.12, f"one under the other ({heights})")
    edit(track, "rename_socket", nodeId=second, title="Rate")
    edit(track, "move_boundary", nodeId=second, by=-1)
    order = [node["id"] for node in graph(track)[0] if node["id"] in (first, second)]
    check(order == [second, first], "an input named and put before another")
    edit(track, "undo")
    order = [node["id"] for node in graph(track)[0] if node["id"] in (first, second)]
    check(order == [first, second], "in one step")
    edit(track, "remove_socket", nodeId=first)
    check(all(node["id"] != first for node in graph(track)[0]), "and taken out")
    # Whatever the language, a card's settings are in English.
    spoken = need("status").get("language", "en")
    need("set_language", code="fr")
    lfo = need("add_node", track=track, key="lfo-core", x=0.5, y=0.8)["id"]
    told = next(node for node in need("get_track_graph", track=track)["nodes"] if node["id"] == lfo)
    names = [parameter["label"] for parameter in told["parameters"]]
    check(names[:4] == ["Rate", "Depth", "Offset", "Shape"], f"a card's settings in English in a French session ({names})")
    need("set_language", code=spoken)


def tidying() -> None:
    need("new_project")
    need("workshop", action="new", name="Tidy")
    track = "workshop"
    # (Apart, but in no order: one over another is tidied as soon as it is seen.)
    ids = [need("add_node", track=track, key=key, x=x, y=y)["id"] for key, x, y in (
        ("gain", 1.6, 0.1), ("drive", 0.9, 0.9), ("lowpass", 1.4, 0.8), ("delay", 0.3, 0.5), ("lfo-core", 1.1, 0.2), ("map-range", 0.5, 1.2))]
    nodes, _ = graph(track)
    into = next(node["id"] for node in nodes if node["type"].startswith("graph-audio-input"))
    out = next(node["id"] for node in nodes if node["type"].startswith("graph-audio-output"))
    for cable in graph(track)[1]:
        edit(track, "cut", source=cable["source"], destination=cable["destination"])
    for a, b in zip([into, *ids[:4]], [*ids[:4], out]):
        need("connect", track=track, source=a, destination=b)
    before = {item["id"]: (item["x"], item["y"]) for item in edit(track, "status")["cards"]}
    check(edit(track, "tidy")["moved"], "the graph is tidied")
    places = {item["id"]: (item["x"], item["y"]) for item in edit(track, "status")["cards"]}
    chain = [places[node][0] for node in (into, *ids[:4], out)]
    check(chain == sorted(chain) and len(set(chain)) == len(chain), "the sound goes from left to right")
    need("ui_spots", record=True)
    keys("escape")
    wait(10)
    whole_graph()
    seen = [value for key, value in spots().items() if key.startswith("card:")]
    over = [(a, b) for index, a in enumerate(seen) for b in seen[index + 1:]
            if abs(a["x"] - b["x"]) < (a["width"] + b["width"]) / 2 - 1 and abs(a["y"] - b["y"]) < (a["height"] + b["height"]) / 2 - 1]
    check(len(seen) >= 6 and not over, f"no card over another ({len(seen)} seen)")
    edit(track, "undo")
    after = {item["id"]: (item["x"], item["y"]) for item in edit(track, "status")["cards"]}
    check(after == before, "in one step")


# ---- The hand ----------------------------------------------------------------------------------------


def hand() -> None:
    need("new_project")
    need("ui_spots", record=True)
    need("workshop", action="new", name="Hand")
    track = "workshop"
    ids = {key: need("add_node", track=track, key=key, x=x, y=y)["id"]
           for key, x, y in (("gain", 0.3, 0.3), ("map-range", 0.3, 0.75), ("value-add", 0.62, 0.8), ("delay", 6.0, 5.0))}
    need("set_node", track=track, nodeId=ids["delay"], title="Slow Echo")
    keys("escape")
    wait(5)
    at = spot(f"card:{ids['gain']}")
    do({"type": "move", "x": at["x"], "y": at["y"] - at["height"]}, {"type": "wait", "frames": 2}, {"type": "down"}, {"type": "wait", "frames": 1},
       {"type": "up"}, {"type": "wait", "frames": 2})

    # Found, however far.
    check(f"card:{ids['delay']}" not in spots(), "a card far away is out of sight")
    keys("ctrl", "f")
    do({"type": "text", "text": "slow ec"}, {"type": "wait", "frames": 30})
    found = spots()
    check(f"card:{ids['delay']}" in found and [item["nodeId"] for item in edit(track, "find", text="slow ec")["cards"]] == [ids["delay"]],
          "Ctrl+F brings it in sight")
    if shot := os.environ.get("CYDAW_GRAPH_SHOTS"):
        need("snapshot", path=str(Path(shot) / "find.png"))
    keys("escape")
    wait(20)
    check(f"card:{ids['delay']}" not in spots() and f"card:{ids['gain']}" in spots(), "Escape goes back to where it was")

    # The palette by the keyboard: a node by its initials, one by the arrows.
    count = len(graph(track)[0])
    do({"type": "key", "key": "tab"}, {"type": "wait", "frames": 3}, {"type": "text", "text": "mr"}, {"type": "wait", "frames": 3},
       {"type": "key", "key": "enter"}, {"type": "wait", "frames": 4})
    check(edit(track, "palette", text="mr")["keys"][0] == "map-range", "initials name a node")
    check(len(graph(track)[0]) == count + 1 and sum(node["type"] == "map-range" for node in graph(track)[0]) == 2, "Tab, its initials, Enter: it is there")
    keys("ctrl", "z")
    do({"type": "key", "key": "tab"}, {"type": "wait", "frames": 4}, {"type": "key", "key": "enter"}, {"type": "wait", "frames": 4})
    check(sum(node["type"] == "map-range" for node in graph(track)[0]) == 2, "the one used last is offered first")
    keys("ctrl", "z")
    check(len(graph(track)[0]) == count, "each in one step")

    # A value typed on an input with nothing in it.
    keys("escape")
    need("set_node", track=track, nodeId=ids["delay"], x=0.9, y=0.25)
    whole_graph()
    field = spot(f"value:{ids['value-add']}:")
    where = {"x": field["x"], "y": field["y"]}
    port = int(field["key"].split(":")[2])
    do({"type": "move", **where}, {"type": "wait", "frames": 2}, {"type": "down"}, {"type": "wait", "frames": 1}, {"type": "up"},
       {"type": "wait", "frames": 2}, {"type": "down"}, {"type": "wait", "frames": 1}, {"type": "up"}, {"type": "wait", "frames": 3},
       {"type": "text", "text": "0.25"}, {"type": "key", "key": "enter"}, {"type": "wait", "frames": 4})
    value = next((item.get("value") for item in need("describe_node", track=track, nodeId=ids["value-add"])["ports"] if item["id"] == port), None)
    check(value is not None and abs(value - 0.25) < 1e-4, f"a value typed on a bare input ({value})")

    # A cable told by a name.
    need("connect", track=track, source=ids["map-range"], destination=ids["value-add"])
    wait(3)
    cable = next(item for item in graph(track)[1] if item["source"] == ids["map-range"])
    socket = spot(f"socket:{ids['map-range']}:{cable['sourcePort']}:")
    do({"type": "move", "x": socket["x"], "y": socket["y"]}, {"type": "wait", "frames": 4}, {"type": "key", "key": "n"}, {"type": "wait", "frames": 4},
       {"type": "text", "text": "Depth"}, {"type": "key", "key": "enter"}, {"type": "wait", "frames": 4})
    named = edit(track, "status")["namedCables"]
    check(len(named) == 1 and named[0]["name"] == "Depth", f"a cable told by a name ({named})")
    check(any(key.startswith("name:") for key in spots()), "written at its ends")
    check(len(edit(track, "find", text="depth")["cards"]) == 2, "both its ends found by it")
    if shot := os.environ.get("CYDAW_GRAPH_SHOTS"):
        need("snapshot", path=str(Path(shot) / "names.png"))
    keys("ctrl", "z")
    check(not edit(track, "status")["namedCables"], "drawn again in one step")

    # Watched from the keyboard.
    socket = spot(f"socket:{ids['map-range']}:{cable['sourcePort']}:")
    # (The keyboard has the hand after a name typed, until the mouse moves.)
    do({"type": "move", "x": socket["x"] + 60, "y": socket["y"] + 60}, {"type": "wait", "frames": 2},
       {"type": "move", "x": socket["x"], "y": socket["y"]}, {"type": "wait", "frames": 4}, {"type": "key", "key": "p"}, {"type": "wait", "frames": 4})
    watched = edit(track, "probes")["probes"]
    drawn = [key for key in spots() if key.startswith("probe:")]
    check([(item["nodeId"], item["port"]) for item in watched] == [(ids["map-range"], cable["sourcePort"])] and len(drawn) == 1,
          f"P watches the socket pointed at ({watched}, {drawn})")
    if shot := os.environ.get("CYDAW_GRAPH_SHOTS"):
        need("snapshot", path=str(Path(shot) / "watched.png"))
    do({"type": "key", "key": "p"}, {"type": "wait", "frames": 4})
    check(not edit(track, "probes")["probes"], "P again lets it go")
    told = edit(track, "states")
    check(ids["gain"] in told["nothingArrives"], "a card nothing arrives at is told")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=48110)
    parser.add_argument("--only", default="", help="probes,functions,sockets,tidying,hand")
    options = parser.parse_args()
    work = Path(tempfile.mkdtemp(prefix="cydaw-graph-reading-"))
    for name in ("Roaming", "Local", "Temp", "Devices", "project"):
        (work / name).mkdir()
    (work / "locations.json").write_text(json.dumps({"format": "CyDAW Locations", "version": 1, "folders": {
        "devices": str(work / "Devices"), "presets": str(work / "Presets"), "cache": str(work / "Cache")}}), encoding="utf-8")
    environment = dict(os.environ, APPDATA=str(work / "Roaming"), LOCALAPPDATA=str(work / "Local"), TEMP=str(work / "Temp"),
                       TMP=str(work / "Temp"), CYDAW_TEST_VIRTUAL_AUDIO="loopback", CYDAW_NO_RECOVERY="1", CYDAW_SINGLE_VIEWPORT="1",
                       CYDAW_LOCATIONS_FILE=str(work / "locations.json"))
    environment.pop("CYDAW_CONTROL_TOKEN", None)
    live.port = free_port(options.port)
    # (No speaker: the card is the loopback one.)
    process = subprocess.Popen([str(Path(options.exe).resolve()), f"--control-port={live.port}", "--hidden", "--language=en", "--window-size=1600x1000"],
                               env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    steps = {"probes": probes, "functions": lambda: functions(work), "sockets": sockets, "tidying": tidying, "hand": hand}
    try:
        end = time.monotonic() + 60
        while True:
            try:
                request({"cmd": "ping"})
                break
            except OSError:
                if time.monotonic() > end or process.poll() is not None:
                    raise RuntimeError("the session does not answer") from None
                time.sleep(0.2)
        if "test only" not in str(need("audio_settings").get("type")):
            raise RuntimeError("not the loopback card")
        for name in [name for name in options.only.split(",") if name] or steps:
            print(f"-- {name}", flush=True)
            try:
                steps[name]()
            except (RuntimeError, StopIteration, KeyError, IndexError) as error:
                failures.append(f"{name}: {error!r}")
                print("FAIL", name, repr(error), flush=True)
    except Exception as error:  # noqa: BLE001 - a test says what stopped it
        failures.append(str(error))
        print("FAIL", repr(error), flush=True)
    finally:
        try:
            request({"cmd": "quit"})
            process.wait(20)
        except Exception:  # noqa: BLE001
            process.kill()
        shutil.rmtree(work, ignore_errors=True)
    print(f"{len(failures)} failure(s)", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
