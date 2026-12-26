"""A clip is a window on its content, with a loop of its own. Silent, hidden.

    python tests/v2_clip_window_check.py --exe "<CyDAW 2.exe>" [--port 47990]

What is heard is measured in an offline export of the arrangement, half second by half second.

* An audio clip longer than its sound: silence after it; its loop on, it turns, the loop
  anywhere in the clip, what is before it played once.
* Its left edge moved in then out: the music keeps its place, nothing is lost.
* Its content slid under its edges; consolidated: one sound, the same heard.
* A MIDI clip's loop, anywhere in it; its notes outside of its edges kept, not heard.
* A MIDI clip's own curves: they follow its beats and its loop, move with it, are undone in
  one step, come back with the project; a launcher clip has its own.
* An audio clip's own curves and stretch points stay under the music when an edge moves
  or when it is cut.
* A track taken away comes back in one step; Ctrl+Z again does not empty its clips, nor after a
  project is opened.
* A track holds more than 64 sounds, saved and opened again.
* Inserting a device takes nothing away from the track.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import array
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path

from control_port import exchange, free_port

failures: list[str] = []
port = 47990
RATE = 48_000
# The sound's four half seconds, each its own pitch.
PITCHES = (200, 400, 800, 1600)


def request(command: dict) -> dict:
    return exchange(port, command, 90)


def need(command: dict, what: str = "") -> dict:
    answer = request(command)
    if not answer.get("ok"):
        raise RuntimeError(f"{what or command.get('cmd')}: {answer.get('error')}")
    return answer.get("result", {})


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def edit(action: str, **more) -> dict:
    return need({"cmd": "arrangement_edit", "action": action, **more}, action)


def undo(command: str = "undo") -> bool:
    return bool(need({"cmd": command}, command)["done"])


def near(a: float, b: float, by: float = 0.01) -> bool:
    return abs(a - b) <= by


def make_sound(path: Path, pitches=PITCHES) -> None:
    samples = array.array("h")
    for pitch in pitches:
        samples.extend(int(12_000 * math.sin(2 * math.pi * pitch * n / RATE)) for n in range(RATE // 2))
    with wave.open(str(path), "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(RATE)
        file.writeframes(samples.tobytes())


class Heard:
    """The arrangement as it is exported."""

    def __init__(self, folder: Path, seconds: float) -> None:
        Heard.count = getattr(Heard, "count", 0) + 1
        path = folder / f"heard{Heard.count}.wav"
        # (A silent session's speakers stay off; its master starts at -60 dB.)
        need({"cmd": "set_master_gain", "gainDb": 0}, "master")
        need({"cmd": "render_arrangement", "path": str(path), "to": seconds, "bitsPerSample": 16}, "render")
        with wave.open(str(path), "rb") as file:
            channels = file.getnchannels()
            samples = array.array("h", file.readframes(file.getnframes()))
        self.left = samples[::channels]

    def middle(self, half: float) -> array.array:
        first = int((half * 0.5 + 0.1) * RATE)
        return self.left[first:first + int(0.3 * RATE)]

    def level(self, half: float) -> float:
        part = self.middle(half)
        power = sum(value * value for value in part[::3]) / max(1, len(part[::3]))
        return 10 * math.log10(max(power, 1e-3) / 32768.0 ** 2)

    def pitch(self, half: float) -> int:
        part = self.middle(half)
        if self.level(half) < -70:
            return 0
        rising = sum(1 for before, after in zip(part, part[1:]) if before < 0 <= after)
        measured = rising / 0.3
        return min(PITCHES, key=lambda pitch: abs(pitch - measured))

    def song(self, halves: int) -> str:
        """Its half seconds: 1 to 4 for the sound's, - for silence."""
        return "".join("-" if not (pitch := self.pitch(half)) else str(PITCHES.index(pitch) + 1) for half in range(halves))


def main() -> int:
    global port
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=port)
    args = parser.parse_args()
    port = free_port(args.port)
    scratch = Path(tempfile.mkdtemp(prefix="cydaw-clip-window-"))
    locations = scratch / "Locations.json"
    locations.write_text(json.dumps({"format": "CyDAW Locations", "version": 1, "folders": {
        name: str(scratch / name) for name in ("foundry", "presets", "cache", "devices")}}), encoding="utf-8")
    environment = dict(os.environ, APPDATA=str(scratch / "Roaming"), LOCALAPPDATA=str(scratch / "Local"),
                       CYDAW_NO_RECOVERY="1", CYDAW_LOCATIONS_FILE=str(locations))
    process = subprocess.Popen([str(Path(args.exe).resolve()), f"--control-port={port}", "--silent", "--hidden",
                                "--window-size=1400x900"], env=environment, stdin=subprocess.DEVNULL,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(300):
            try:
                request({"cmd": "ping"})
                break
            except OSError:
                time.sleep(0.2)
        if not need({"cmd": "status"}).get("speakersSilenced"):
            raise RuntimeError("the session is not silent")
        audio_checks(scratch)
        curve_checks(scratch)
        midi_checks(scratch)
        track_checks(scratch)
        errors = need({"cmd": "status"}).get("imguiErrorCount", 0)
        check(errors == 0, "no interface error")
    finally:
        if process.poll() is None:
            try:
                request({"cmd": "quit", "force": True})
                process.wait(timeout=20)
            except (OSError, subprocess.TimeoutExpired):
                process.kill()
                process.wait(timeout=10)
        shutil.rmtree(scratch, ignore_errors=True)
    print(f"{len(failures)} failures" if failures else "clip window: all checks hold", flush=True)
    return 1 if failures else 0


def audio_checks(scratch: Path) -> None:
    need({"cmd": "set_tempo", "bpm": 120})
    sound = scratch / "steps.wav"
    make_sound(sound)
    track = need({"cmd": "add_audio_track", "file": str(sound)})["name"]

    def clip() -> dict:
        return need({"cmd": "list_audio_clips", "track": track})["clips"][0]

    picked = [{"track": track, "clip": clip()["id"]}]
    edit("select", clips=picked)
    check(Heard(scratch, 3).song(6) == "1234--", "the sound's four steps, then nothing")
    edit("trim", edge="right", at=5.0)
    song = Heard(scratch, 5).song(10)
    check(near(clip()["duration"], 5) and song == "1234------", f"longer than its sound, not looped: silence after it ({song})")

    # A loop in the middle of it: what is before is played once.
    need({"cmd": "set_audio_clip_bounds", "track": track, "clipId": clip()["id"], "looping": True, "loopStart": 0.5, "loopEnd": 1.5})
    now = clip()
    song = Heard(scratch, 5).song(10)
    check(now["looping"] and near(now["loopStart"], 0.5) and near(now["loopEnd"], 1.5) and near(now["turn"], 1)
          and song == "1232323232", f"its loop turns in the arrangement ({song}, {now['turn']})")
    check(undo() and Heard(scratch, 5).song(10) == "1234------" and undo("redo") and Heard(scratch, 5).song(10) == "1232323232",
          "the loop is one step of the history")

    # Its left edge: the music stays where it is.
    edit("trim", edge="left", at=1.0)
    now = clip()
    song = Heard(scratch, 5).song(10)
    check(near(now["start"], 1) and near(now["duration"], 4) and song == "--32323232", f"its left edge moved in: the music keeps its place ({song})")
    edit("trim", edge="left", at=0.0)
    song = Heard(scratch, 5).song(10)
    check(near(clip()["start"], 0) and song == "1232323232", f"moved out again: nothing was lost ({song})")

    # The project written and read.
    project = scratch / "loops.cydaw"
    need({"cmd": "save_project", "path": str(project)})
    need({"cmd": "open_project", "path": str(project)})
    track = need({"cmd": "status"})["order"][0]["name"]
    now = clip()
    song = Heard(scratch, 5).song(10)
    check(now["looping"] and near(now["loopStart"], 0.5) and song == "1232323232", f"saved and opened again ({song})")
    picked = [{"track": track, "clip": now["id"]}]

    # A project from before: looped clips played once; it still does.
    document = json.loads(project.read_text(encoding="utf-8"))

    def older(value) -> None:
        if isinstance(value, dict):
            value.pop("window", None)
            for item in value.values():
                older(item)
        elif isinstance(value, list):
            for item in value:
                older(item)

    older(document)
    old = scratch / "older.cydaw"
    old.write_text(json.dumps(document), encoding="utf-8")
    need({"cmd": "open_project", "path": str(old)})
    song = Heard(scratch, 5).song(10)
    check(song == "1234------", f"a project from before keeps its sound ({song})")
    need({"cmd": "open_project", "path": str(project)})
    picked = [{"track": track, "clip": clip()["id"]}]
    edit("select", clips=picked)

    # Consolidated: one clip that plays what was heard.
    edit("consolidate")
    now = clip()
    song = Heard(scratch, 5).song(10)
    check(not now["looping"] and near(now["duration"], 5) and song == "1232323232", f"consolidated: the same heard, without a loop ({song})")
    undo()

    # Its content slid by half a second under its edges.
    need({"cmd": "set_audio_clip_bounds", "track": track, "clipId": clip()["id"], "looping": False, "duration": 2.0,
          "loopStart": 0.0, "loopEnd": 2.0})
    edit("select", clips=[{"track": track, "clip": clip()["id"]}])
    before = Heard(scratch, 3).song(6)
    edit("slide", at=0.5)
    after = clip()
    song = Heard(scratch, 3).song(6)
    check(before == "1234--" and near(after["start"], 0) and near(after["duration"], 2) and song in ("-123--", "234---"),
          f"its content slides, its edges do not ({before}, {song})")
    check(undo() and Heard(scratch, 3).song(6) == "1234--", "undone")
    edit("double")
    song = Heard(scratch, 4).song(8)
    check(near(clip()["duration"], 4) and song == "12341234", f"doubled: its content twice ({song})")


def curve_checks(scratch: Path) -> None:
    need({"cmd": "new_project"})
    need({"cmd": "set_tempo", "bpm": 120})
    track = need({"cmd": "add_audio_track", "file": str(scratch / "steps.wav")})["name"]

    def clips() -> list[dict]:
        return sorted(need({"cmd": "list_audio_clips", "track": track})["clips"], key=lambda clip: clip["start"])

    flat = Heard(scratch, 2)
    first = clips()[0]["id"]
    # Its third half second 40 dB down.
    need({"cmd": "clip_lanes", "track": track, "clipId": first,
          "lanes": {"volume": [[0, 0], [0.99, 0], [1.0, -40], [1.49, -40], [1.5, 0]]}})

    def falls() -> list[int]:
        heard = Heard(scratch, 2)
        return [round(heard.level(half) - flat.level(half)) if heard.level(half) > -90 else None for half in range(4)]

    before = falls()
    check(before == [0, 0, -40, 0], f"a sound's clip has its own curve ({before})")
    edit("select", clips=[{"track": track, "clip": first}])
    edit("trim", edge="left", at=0.5)
    now = falls()
    check(now == [None, 0, -40, 0], f"its left edge in: the curve stays under the music ({now})")
    edit("trim", edge="left", at=0.0)
    now = falls()
    check(now == before, f"and out again ({now})")
    need({"cmd": "split_audio_clip", "track": track, "clipId": first, "at": 0.5})
    now = falls()
    check(len(clips()) == 2 and now == before, f"cut in two: each half has its part of the curve ({now})")

    # More than 64 on a track.
    need({"cmd": "new_project"})
    track = need({"cmd": "add_audio_track", "file": str(scratch / "steps.wav")})["name"]
    first = clips()[0]["id"]
    for index in range(1, 80):
        need({"cmd": "duplicate_audio_clip", "track": track, "clipId": first, "start": index * 2.0})
    check(len(clips()) == 80, f"a track holds 80 sounds ({len(clips())})")
    project = scratch / "many.cydaw"
    need({"cmd": "save_project", "path": str(project)})
    need({"cmd": "open_project", "path": str(project)})
    check(len(clips()) == 80, f"saved and opened again, all of them ({len(clips())})")


def track_checks(scratch: Path) -> None:
    need({"cmd": "new_project"})
    track = need({"cmd": "add_midi_track", "name": "Keys"})["name"]
    for index in range(3):
        need({"cmd": "add_midi_clip", "track": track, "name": f"Riff {index}", "startBeats": index * 8, "lengthBeats": 8})
        need({"cmd": "add_notes", "track": track, "clip": f"Riff {index}", "notes": [
            {"note": 60 + step, "start": step, "length": 0.5, "velocity": 0.5} for step in range(6)]})

    def notes() -> list:
        answer = request({"cmd": "list_notes", "track": track})
        return [len(clip["notes"]) for clip in answer["result"]["clips"]] if answer.get("ok") else []

    need({"cmd": "remove_track", "track": track})
    check(notes() == [] and undo() and notes() == [6, 6, 6], "a track taken away comes back with its notes")
    # Putting it back is no step of the person's: going on undoing does not
    # take the notes out of its clips.
    undo()
    undo()
    check(notes() == [6, 6, 6], f"and Ctrl+Z again leaves them in ({notes()})")
    project = scratch / "keys.cydaw"
    need({"cmd": "save_project", "path": str(project)})
    need({"cmd": "open_project", "path": str(project)})
    undone = undo()
    check(not undone and notes() == [6, 6, 6], f"nor right after a project is opened ({undone}, {notes()})")


def midi_checks(scratch: Path) -> None:
    need({"cmd": "new_project"})
    need({"cmd": "set_tempo", "bpm": 120})
    # An instrument that plays a sine: the same four pitches from its notes.
    make_sound(scratch / "sine.wav", (800,) * 4)
    (scratch / "sine.sfz").write_text("<region> sample=sine.wav pitch_keycenter=79 lokey=0 hikey=127\n", encoding="utf-8")
    keys = need({"cmd": "load_sampler", "file": str(scratch / "sine.sfz")})["track"]
    need({"cmd": "sampler_status", "track": keys, "wait": 30})
    release = next(entry for entry in need({"cmd": "list_parameters", "track": keys})["parameters"] if entry["key"].endswith("envelope.release"))
    need({"cmd": "set_parameter", "track": keys, "key": release["key"], "value": release["minimum"]})

    def clips() -> list[dict]:
        found = need({"cmd": "list_notes", "track": keys})["clips"]
        for one in found:
            one["notes"].sort(key=lambda note: note["start"])
        return found

    for one in clips():
        need({"cmd": "remove_clip", "track": keys, "clip": one["name"]})
    # A beat is a half second: a note each, an octave apart.
    made = need({"cmd": "add_midi_clip", "track": keys, "name": "Riff", "startBeats": 0, "lengthBeats": 4})["clipId"]
    need({"cmd": "add_notes", "track": keys, "clip": "Riff", "notes": [
        {"note": note, "start": at, "length": 0.98, "velocity": 0.8} for at, note in enumerate((55, 67, 79, 91))]})
    plain = Heard(scratch, 5)
    check(plain.song(6) == "1234--", f"four notes, a beat each ({plain.song(6)})")
    need({"cmd": "set_midi_clip", "track": keys, "clip": "Riff", "lengthBeats": 10, "looping": True, "loopStartBeats": 1, "loopEndBeats": 3})
    song = Heard(scratch, 5).song(10)
    check(near(clips()[0].get("turnBeats", 0), 2) and song == "1232323232", f"its loop turns, the first beat played once ({song})")
    edit("select", clips=[{"track": keys, "clip": made}])
    edit("trim", edge="left", at=1.0)
    song = Heard(scratch, 5).song(10)
    check(len(clips()[0]["notes"]) == 4 and song == "--32323232", f"its left edge in: its notes kept, in their place ({song})")
    check(undo() and Heard(scratch, 5).song(10) == "1232323232", "undone")

    # Its own curve: down by 40 dB on its third beat, up again.
    flat = Heard(scratch, 5)
    curve = [[0, 0], [1.99, 0], [2.0, -40], [2.99, -40], [3.0, 0]]
    lanes = need({"cmd": "clip_lanes", "track": keys, "clipId": made, "lanes": {"volume": curve}})
    check(lanes.get("unit") == "beats" and len(lanes["lanes"]["volume"]) == 5, "a MIDI clip takes a curve, in beats")
    moved = Heard(scratch, 5)
    falls = [round(moved.level(half) - flat.level(half)) for half in range(10)]
    check(falls == [0, 0, -40, 0, -40, 0, -40, 0, -40, 0], f"it plays with the clip, and with its loop ({falls})")
    check(undo() and not need({"cmd": "clip_lanes", "track": keys, "clipId": made})["lanes"], "undone in one step")
    check(undo("redo") and "volume" in need({"cmd": "clip_lanes", "track": keys, "clipId": made})["lanes"], "and done again")

    # It moves with the clip.
    need({"cmd": "set_midi_clip", "track": keys, "clip": "Riff", "startBeats": 2})
    shifted = Heard(scratch, 6)
    falls = [round(shifted.level(half + 2) - flat.level(half)) for half in range(8)]
    check(falls == [0, 0, -40, 0, -40, 0, -40, 0], f"moved, its curve goes with it ({falls})")
    need({"cmd": "set_midi_clip", "track": keys, "clip": "Riff", "startBeats": 0})

    # A card's knob, by its key.
    need({"cmd": "insert_device", "track": keys, "key": "comp-pro"})
    types = {node["type"] for node in need({"cmd": "get_track_graph", "track": keys})["nodes"]}
    chain = need({"cmd": "insert_device", "track": keys, "key": "clean-channel"})
    check("comp-pro" in types and types <= {node["type"] for node in chain["nodes"]} and len(chain["nodes"]) > len(types),
          "a chain of effects inserted: nothing of the track is taken away")
    knobs = [entry for entry in need({"cmd": "list_parameters", "track": keys})["parameters"] if "comppro.threshold" in entry["key"]]
    check(len(knobs) == 1, "the compressor's threshold is there")
    if knobs:
        knob = knobs[0]
        low, high = float(knob["minimum"]), float(knob["maximum"])
        answer = request({"cmd": "clip_lanes", "track": keys, "clipId": made, "lanes": {knob["key"]: [[0, low], [4, high]]}})
        check(answer.get("ok", False), f"a card's knob has a curve in the clip ({knob['key']}: {answer.get('error', '')})")
    check(not request({"cmd": "clip_lanes", "track": keys, "clipId": made, "lanes": {"nothing": [[0, 1]]}}).get("ok"), "an unknown value is refused")

    # A launcher clip has its own.
    need({"cmd": "add_midi_clip", "track": keys, "name": "Slot", "scene": 0, "lengthBeats": 4})
    need({"cmd": "clip_lanes", "track": keys, "scene": 0, "lanes": {"pan": [[0, -1], [4, 1]]}})

    # The project written and read.
    project = scratch / "lanes.cydaw"
    need({"cmd": "clip_lanes", "track": keys, "clipId": made, "lanes": {entry["key"]: [] for entry in knobs[:1]}})
    before = Heard(scratch, 5)
    need({"cmd": "save_project", "path": str(project)})
    need({"cmd": "open_project", "path": str(project)})
    slot = need({"cmd": "clip_lanes", "track": keys, "scene": 0})["lanes"]
    riff = need({"cmd": "clip_lanes", "track": keys, "clip": "Riff"})["lanes"]
    again = Heard(scratch, 5)
    check(slot == {"pan": [[0, -1], [4, 1]]} and [[round(a, 3), round(b, 3)] for a, b in riff.get("volume", [])] == curve
          and all(near(again.level(half), before.level(half), 0.5) for half in range(10)),
          f"saved and opened again: the curves and their sound ({slot}, {riff})")


if __name__ == "__main__":
    sys.exit(main())
