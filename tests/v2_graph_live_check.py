"""The graph editor: a sound that goes on while its graph is edited, and the
gestures of the hand.

    python tests/v2_graph_live_check.py --exe "<CyDAW 2.exe>" [--port 47959]

The session plays into a loopback card (no speaker): a track records what is
heard while the graph changes.

* A note held on a synth: cards inserted, removed, switched off, a cable cut
  and put back; the note is still there, without a click or a hole.
* A cable whose loss leaves no sound to make keeps the sound from before, and
  says which card is at fault.
* A card listened to alone, then the whole graph again; never in an export.
* With the pointer: a cable drawn, dropped on nothing and a card chosen, a card
  dropped on a cable, a cable bent, cards lined up, copied, commented, taken out
  with their link kept; each undone in one step.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from control_port import exchange, free_port
from v2_transport_check import newest_take, read_wav, write_clicks

ROOT = Path(__file__).resolve().parent.parent
failures: list[str] = []
port = 47959
RATE = 48_000


def request(command: dict) -> dict:
    return exchange(port, command, 60)


def need(cmd: str, **arguments) -> dict:
    answer = request({"cmd": cmd, **arguments})
    if not answer.get("ok"):
        raise RuntimeError(f"{cmd} {arguments}: {answer.get('error')}")
    return answer.get("result") or {}


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def edit(track: str, action: str, **arguments) -> dict:
    return need("graph_edit", track=track, action=action, **arguments)


def graph(track: str) -> tuple[list[dict], list[dict]]:
    told = need("get_track_graph", track=track)
    told = told.get("graph", told)
    return told["nodes"], told["connections"]


def card(track: str, kind: str) -> int:
    return next(node["id"] for node in graph(track)[0] if node["type"].startswith(kind))


# ---- What is heard --------------------------------------------------------------------------------


def jumps(samples: list[float]) -> list[float]:
    """The fourth difference: a jump stands out of a smooth sound."""
    return [abs(samples[i] - 4 * samples[i - 1] + 6 * samples[i - 2] - 4 * samples[i - 3] + samples[i - 4])
            for i in range(4, len(samples))]


def loudness(samples: list[float], window: int) -> list[float]:
    return [(sum(value * value for value in samples[at:at + window]) / window) ** 0.5
            for at in range(0, len(samples) - window, window)]


def listener(work: Path, folder: Path, name: str) -> int:
    need("save_project", path=str(folder / f"{name}.cydaw"))
    write_clicks(work / "silence.wav", RATE, 0.5, ())
    need("add_audio_track", file=str(work / "silence.wav"))
    track = len(need("status")["audioTracks"]) - 1
    need("remove_clip", track=track, clipId=need("list_audio_clips", track=track)["clips"][0]["id"])
    need("arm", track=track, armed=True)
    return track


def held_note(work: Path, folder: Path) -> None:
    need("open_project", path=str(ROOT / "templates" / "01-synthe-et-filtre.cydaw"))
    synth = need("status")["midiTracks"][0]["name"]
    for part in need("list_notes", track=synth)["clips"]:
        need("remove_clip", track=synth, clipId=part["id"])
    need("set_tempo", bpm=120)
    need("add_midi_clip", track=synth, name="held", start=0, length=24)
    need("add_notes", track=synth, clip="held", notes=[{"note": 45, "start": 0, "length": 23, "velocity": 0.8}])
    nodes, cables = graph(synth)
    listener(work, folder, "held")
    need("arm", track=synth, armed=False)
    need("transport", position=0)
    need("record", mode="audio", action="start")
    time.sleep(1.2)
    started = time.monotonic()
    steps: list[str] = []

    def step(what: str, run) -> None:
        steps.append(what)
        run()
        time.sleep(0.25)

    output = next(cable for cable in cables if cable["destination"] in
                  [node["id"] for node in nodes if node["type"] == "master" or node["type"].startswith("graph-audio-output")])
    ends = {"source": output["source"], "destination": output["destination"]}
    made: dict[str, int] = {}
    step("a gain inserted", lambda: made.update(gain=edit(synth, "insert", key="gain", **ends)["nodeIds"][0]))
    step("a chorus inserted", lambda: made.update(chorus=edit(synth, "insert", key="chorus", source=made["gain"],
                                                             destination=output["destination"])["nodeIds"][0]))
    step("a card laid beside", lambda: need("add_node", track=synth, key="lowpass", x=0.5, y=0.9))
    step("the chorus off", lambda: edit(synth, "bypass", nodeIds=[made["chorus"]], on=True))
    step("the chorus on", lambda: edit(synth, "bypass", nodeIds=[made["chorus"]], on=False))
    step("the gain moved", lambda: edit(synth, "move", nodeIds=[made["gain"]], dx=0.05, dy=0.1))
    step("both taken out", lambda: edit(synth, "remove", nodeIds=[made["gain"], made["chorus"]], keepCables=True))
    step("undone", lambda: need("undo"))
    step("done again", lambda: need("redo"))
    # A cable the instrument cannot do without.
    needed = next(cable for cable in cables if cable["kind"] == 0 and cable["destination"] != output["destination"])
    link = {"source": needed["source"], "destination": needed["destination"], "sourcePort": needed["sourcePort"],
            "destinationPort": needed["destinationPort"]}
    step("a needed cable cut", lambda: edit(synth, "cut", **link))
    told = edit(synth, "status")
    check(told["problem"] == "broken" and told["soundHeld"] and told.get("problemNode"),
          f"a graph that no longer makes a sound says where ({told.get('message')})")
    step("the cable back", lambda: need("undo"))
    told = edit(synth, "status")
    check(told["problem"] == "none" and not told["soundHeld"], "put back, nothing is wrong")
    during = time.monotonic() - started
    need("record", mode="audio", action="stop")
    _, _, samples = read_wav(newest_take(folder))
    first = next(index for index, value in enumerate(samples) if abs(value) > 0.001)
    steady = samples[first + int(0.6 * RATE):first + int(1.1 * RATE)]
    edited = samples[first + int(1.15 * RATE):first + int((1.1 + during) * RATE)]
    before, after = max(jumps(steady)), max(jumps(edited))
    print(f"     {len(steps)} edits in {during:.1f} s; jump {before:.5f} held, {after:.5f} edited", flush=True)
    check(after < max(before * 2.0, 0.004), "a held note does not click while its graph is edited")
    # (The filter moves, the chorus takes some of it away: what is looked for
    # is a hole.)
    quiet, held = min(loudness(edited, 480)), min(loudness(steady, 480))
    check(quiet > held * 0.1 and quiet > 0.001, f"nor stops ({quiet:.4f}, {held:.4f} before)")


def listening(work: Path) -> None:
    need("new_project")
    source = work / "tone.wav"
    import math
    import struct
    import wave
    with wave.open(str(source), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes(b"".join(struct.pack("<h", int(9_000 * math.sin(2 * math.pi * 220 * i / RATE))) for i in range(RATE * 2)))
    track = need("add_audio_track", file=str(source))["name"]
    gain = need("insert_device", track=track, key="gain")
    nodes, cables = graph(track)
    first = next(node["id"] for node in nodes if node["type"] == "gain")
    need("set_node_parameter", track=track, nodeId=first, parameter="gain.db", value=-60)
    del gain, cables
    into = next(node["id"] for node in nodes if node["type"].startswith("graph-audio-input"))
    check(edit(track, "listen", nodeId=into)["listening"] == into, "the track's input is listened to")
    check(edit(track, "status")["listening"] == into, "and the graph says so")
    out = work / "listened.wav"
    need("render_arrangement", path=str(out), to=1.0)
    _, _, samples = read_wav(out)
    check(max(abs(value) for value in samples) < 0.01, "an export is the whole graph, whatever is listened to")
    check(edit(track, "status")["listening"] == 0, "listening ended with it")
    check(not request({"cmd": "graph_edit", "track": track, "action": "listen", "nodeId": 987_654})["ok"], "no such card to listen to")


# ---- The hand ---------------------------------------------------------------------------------------


def spots() -> dict[str, dict]:
    need("ui_input", events=[{"type": "wait", "frames": 3}])
    return {spot["key"]: spot for spot in need("ui_spots", record=True)["spots"]}


def do(*events: dict) -> None:
    need("ui_input", events=[*events, {"type": "wait", "frames": 3}])


def drag(start: tuple[float, float], end: tuple[float, float], key: str = "") -> None:
    way = [{"type": "move", "x": start[0] + (end[0] - start[0]) * t / 8, "y": start[1] + (end[1] - start[1]) * t / 8} for t in range(1, 9)]
    hold = [{"type": "key", "key": key, "down": True}] if key else []
    free = [{"type": "key", "key": key, "down": False}] if key else []
    do({"type": "move", "x": start[0], "y": start[1]}, {"type": "wait", "frames": 2}, *hold, {"type": "down"}, {"type": "wait", "frames": 1},
       *way, {"type": "wait", "frames": 2}, {"type": "up"}, {"type": "wait", "frames": 1}, *free)


def gestures(work: Path) -> None:
    need("new_project")
    need("ui_spots", record=True)
    need("workshop", action="new", name="Hand")
    track = "workshop"
    nodes, _ = graph(track)
    into = next(node["id"] for node in nodes if node["type"].startswith("graph-audio-input"))
    out = next(node["id"] for node in nodes if node["type"].startswith("graph-audio-output"))
    for cable in graph(track)[1]:
        edit(track, "cut", source=cable["source"], destination=cable["destination"])
    ids = {}
    need("set_node", track=track, nodeId=into, x=0.02, y=0.3)
    need("set_node", track=track, nodeId=out, x=1.1, y=0.3)
    for index, kind in enumerate(("gain", "drive", "lowpass")):
        ids[kind] = need("add_node", track=track, key=kind, x=0.24 + 0.28 * index, y=0.3 + 0.03 * index)["id"]
    # The graph taken in hand by a click on its background, seen whole.
    middle = spots()[f"card:{ids['gain']}"]
    do({"type": "move", "x": middle["x"], "y": middle["y"] - middle["height"]}, {"type": "wait", "frames": 2}, {"type": "down"},
       {"type": "wait", "frames": 1}, {"type": "up"}, {"type": "wait", "frames": 2}, {"type": "key", "key": "f"}, {"type": "wait", "frames": 30})

    def socket(node: int, way: str) -> tuple[float, float]:
        spot = next(spot for key, spot in sorted(spots().items()) if key.startswith(f"socket:{node}:") and key.endswith(f":{way}"))
        return spot["x"], spot["y"]

    def header(node: int) -> tuple[float, float]:
        spot = spots()[f"card:{node}"]
        return spot["x"] - spot["width"] * 0.2, spot["y"] - spot["height"] / 2 + 8

    def keys(*names: str) -> None:
        *hold, last = names
        do(*[{"type": "key", "key": key, "down": True} for key in hold], {"type": "key", "key": last}, {"type": "wait", "frames": 2},
           *[{"type": "key", "key": key, "down": False} for key in reversed(hold)])

    def joined(a: int, b: int) -> bool:
        return any(cable["source"] == a and cable["destination"] == b for cable in graph(track)[1])

    drag(socket(into, "out"), socket(ids["gain"], "in"))
    check(joined(into, ids["gain"]), "a cable drawn from a socket to another")
    drag(socket(ids["gain"], "out"), header(out))
    check(joined(ids["gain"], out), "a cable dropped on a card finds its socket")
    # The end of a cable, taken from the input it feeds.
    drag(socket(out, "in"), socket(ids["lowpass"], "in"))
    check(joined(ids["gain"], ids["lowpass"]) and not joined(ids["gain"], out), "a cable's end moved to another socket")
    drag(socket(ids["lowpass"], "out"), socket(out, "in"))
    check(joined(ids["lowpass"], out), "the row is whole")

    # A card dropped on a cable: over the gain's cable.
    a, b = socket(ids["gain"], "out"), socket(ids["lowpass"], "in")
    spot = spots()[f"card:{ids['drive']}"]
    grip = header(ids["drive"])
    drag(grip, ((a[0] + b[0]) / 2 + grip[0] - spot["x"], (a[1] + b[1]) / 2 + 2))
    check(joined(ids["gain"], ids["drive"]) and joined(ids["drive"], ids["lowpass"]) and not joined(ids["gain"], ids["lowpass"]),
          "a card dropped on a cable takes its place there")
    keys("ctrl", "z")
    check(joined(ids["gain"], ids["lowpass"]) and not joined(ids["gain"], ids["drive"]), "undone in one step")
    keys("ctrl", "y")

    # A cable let go over nothing: what to put there is asked, and cabled.
    a = socket(ids["lowpass"], "out")
    count = len(graph(track)[0])
    drag(a, (a[0] + 40, a[1] + 190))
    do({"type": "text", "text": "delay"}, {"type": "wait", "frames": 3}, {"type": "key", "key": "enter"}, {"type": "wait", "frames": 3})
    nodes, _ = graph(track)
    fresh = [node["id"] for node in nodes if node["id"] not in ids.values() and node["id"] not in (into, out)]
    check(len(nodes) == count + 1 and len(fresh) == 1 and joined(ids["lowpass"], fresh[0]), "a cable dropped on nothing brings a card, cabled")
    keys("ctrl", "z")
    check(len(graph(track)[0]) == count, "undone in one step, card and cable")

    # A cable bent by the hand.
    a, b = socket(ids["lowpass"], "out"), socket(out, "in")
    centre = ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2)
    drag(centre, (centre[0], centre[1] + 70))
    led = edit(track, "status")["ledCables"]
    check(len(led) == 1 and len(led[0]["points"]) == 1, "a cable dragged is led through a point")
    keys("ctrl", "z")
    check(not edit(track, "status")["ledCables"], "undone, it is straight again")

    # The keys: cards picked with Ctrl, lined up, copied, commented, removed.
    def click(node: int, key: str = "") -> None:
        # (Not so soon after the one before that it makes a double click.)
        time.sleep(0.5)
        at = header(node)
        hold = [{"type": "key", "key": key, "down": True}] if key else []
        free = [{"type": "key", "key": key, "down": False}] if key else []
        do({"type": "move", "x": at[0], "y": at[1]}, {"type": "wait", "frames": 2}, *hold, {"type": "down"}, {"type": "wait", "frames": 1},
           {"type": "up"}, {"type": "wait", "frames": 1}, *free)

    def places() -> dict[int, tuple[float, float]]:
        return {item["id"]: (item["x"], item["y"]) for item in edit(track, "status")["cards"]}

    do({"type": "key", "key": "escape"})
    click(ids["gain"])
    click(ids["lowpass"], "ctrl")
    keys("shift", "w")
    at = places()
    check(abs(at[ids["gain"]][1] - at[ids["lowpass"]][1]) < 1e-5, "cards lined up by their tops")
    count = len(graph(track)[0])
    keys("ctrl", "c")
    keys("ctrl", "v")
    check(len(graph(track)[0]) == count + 2, "cards copied and pasted")
    keys("ctrl", "z")
    check(len(graph(track)[0]) == count, "pasted in one step")
    click(ids["drive"])
    keys("c")
    do({"type": "text", "text": "Tone"}, {"type": "key", "key": "enter"})
    comments = edit(track, "status")["comments"]
    check(len(comments) == 1 and comments[0]["title"] == "Tone", f"a comment around the card picked, named at once ({comments})")
    before, comment = places()[ids["drive"]], comments[0]
    click(ids["drive"])
    keys("b")
    check(next(item for item in edit(track, "status")["cards"] if item["id"] == ids["drive"])["bypassed"], "B switches the card off")
    keys("b")
    keys("s")
    check(edit(track, "status")["listening"] == ids["drive"], "S listens to the card")
    keys("s")
    check(edit(track, "status")["listening"] == 0, "S again hears the whole graph")
    keys("shift", "delete")
    check(joined(ids["gain"], ids["lowpass"]) and len(graph(track)[0]) == count - 1, "Shift+Del takes the card out, its link kept")
    keys("ctrl", "z")
    check(joined(ids["gain"], ids["drive"]) and joined(ids["drive"], ids["lowpass"]), "undone in one step")
    # The comment takes its card along.
    edit(track, "comment", commentId=comment["commentId"], x=comment["x"] + 0.0)
    del before
    if shot := os.environ.get("CYDAW_GRAPH_SHOT"):
        need("snapshot", path=shot)
    # Off its needed cable, the workshop's sound is silent, and says why.
    edit(track, "cut", source=ids["lowpass"], destination=out)
    told = edit(track, "status")
    check(told["problem"] == "silent" and told.get("message"), f"an output with nothing on it is told ({told.get('message')})")


def main() -> int:
    global port
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=port)
    parser.add_argument("--only", default="", help="held,listening,gestures")
    options = parser.parse_args()
    exe = Path(options.exe).resolve()
    work = Path(tempfile.mkdtemp(prefix="cydaw-graph-"))
    folder = work / "project"
    folder.mkdir()
    for name in ("Roaming", "Local", "Temp"):
        (work / name).mkdir()
    environment = dict(os.environ, APPDATA=str(work / "Roaming"), LOCALAPPDATA=str(work / "Local"), TEMP=str(work / "Temp"),
                       TMP=str(work / "Temp"), CYDAW_TEST_VIRTUAL_AUDIO="loopback", CYDAW_NO_RECOVERY="1", CYDAW_SINGLE_VIEWPORT="1",
                       CYDAW_LOCATIONS_FILE=str(work / "locations.json"))
    environment.pop("CYDAW_CONTROL_TOKEN", None)
    port = free_port(options.port)
    # (No speaker: the card is the loopback one.)
    process = subprocess.Popen([str(exe), f"--control-port={port}", "--hidden", "--language=en", "--window-size=1600x1000"], env=environment,
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    steps = {"held": lambda: held_note(work, folder), "listening": lambda: listening(work), "gestures": lambda: gestures(work)}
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
        settings = need("audio_settings")
        if "test only" not in str(settings.get("type")):
            raise RuntimeError(f"not the loopback card: {settings.get('type')}")
        for name in [name for name in options.only.split(",") if name] or steps:
            steps[name]()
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
