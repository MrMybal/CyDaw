"""The arrangement's clips cut, copied, pasted, duplicated, split and trimmed. Silent.

    python tests/v2_arrangement_clipboard_check.py --exe "<CyDAW 2.exe>" [--port 47862]

* An audio and a MIDI clip on two tracks copied together and pasted at a time: on the
  selected track and the one under it, the times between them kept; tracks that are not
  there are made.
* One undo takes the whole paste back, a redo puts it back; undo follows the order things
  were done in, clips, notes and devices alike.
* Cut leaves the clips' place empty; the copies outlive their originals.
* A selection duplicated comes right after itself, its gaps kept.
* A MIDI clip split: each half shows its part of the notes, the others kept under its edges;
  its left edge moved in then out: the notes keep their place in the song; undone, as before.
* One colour for the clips picked, audio and MIDI, undone together.
* A track removed comes back with its clips, in its place, by one undo.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path

from control_port import exchange, free_port

failures: list[str] = []
port = 47862


def request(command: dict) -> dict:
    return exchange(port, command, 60)


def need(command: dict, what: str) -> dict:
    answer = request(command)
    if not answer.get("ok"):
        raise RuntimeError(f"{what}: {answer.get('error')}")
    return answer.get("result", {})


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def edit(action: str, **more) -> dict:
    return need({"cmd": "arrangement_edit", "action": action, **more}, action)


def audio(track: str) -> list[dict]:
    return sorted(need({"cmd": "list_audio_clips", "track": track}, "audio clips")["clips"], key=lambda clip: clip["start"])


def midi(track: str) -> list[dict]:
    clips = need({"cmd": "list_notes", "track": track}, "MIDI clips")["clips"]
    for clip in clips:
        clip["notes"].sort(key=lambda note: (note["start"], note["note"]))
    return sorted(clips, key=lambda clip: clip["startBeats"])


def near(a: float, b: float, by: float = 0.01) -> bool:
    return abs(a - b) <= by


def shown(clip: dict) -> list[tuple]:
    """Its notes between its edges, cut there: (start, length, note) in its beats."""
    return [(round(start, 3), round(end - start, 3), note["note"]) for note in clip["notes"]
            if (end := min(note["start"] + note["length"], clip["lengthBeats"])) > (start := max(0.0, note["start"]))]


def heard(track: str) -> list[tuple]:
    """Each note where it sounds in the song (between its clip's edges)."""
    return sorted((round(clip["startBeats"] + start, 3), length, note) for clip in midi(track) for start, length, note in shown(clip))


def undo(command: str = "undo") -> bool:
    return bool(need({"cmd": command}, command)["done"])


def make_tone(path: Path) -> None:
    with wave.open(str(path), "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(48_000)
        file.writeframes(b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 330 * n / 48_000))) for n in range(96_000)))


def main() -> int:
    global port
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=port)
    args = parser.parse_args()
    port = free_port(args.port)
    scratch = Path(tempfile.mkdtemp(prefix="cydaw-clipboard-check-"))
    locations = scratch / "Locations.json"
    locations.write_text(json.dumps({"format": "CyDAW Locations", "version": 1, "folders": {
        name: str(scratch / name) for name in ("foundry", "presets", "cache", "devices")}}), encoding="utf-8")
    environment = dict(os.environ, APPDATA=str(scratch / "Roaming"), LOCALAPPDATA=str(scratch / "Local"),
                       CYDAW_NO_RECOVERY="1", CYDAW_LOCATIONS_FILE=str(locations))
    process = subprocess.Popen([str(Path(args.exe).resolve()), f"--control-port={port}", "--silent", "--window-size=1400x900"],
                               env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(300):
            try:
                request({"cmd": "ping"})
                break
            except OSError:
                time.sleep(0.2)
        if not need({"cmd": "status"}, "status").get("speakersSilenced"):
            raise RuntimeError("the session is not silent")
        need({"cmd": "set_master_gain", "gainDb": -60, "muted": True}, "master")
        need({"cmd": "set_tempo", "bpm": 120}, "tempo")
        tone = scratch / "tone.wav"
        make_tone(tone)

        # A sound of 2 s at 0, four beats of notes at beat 2 (1 s).
        sound = need({"cmd": "add_audio_track", "file": str(tone)}, "audio track")["name"]
        keys = need({"cmd": "add_midi_track", "name": "Keys"}, "MIDI track")["name"]
        for clip in midi(keys):
            need({"cmd": "remove_clip", "track": keys, "clip": clip["name"]}, "clip removed")
        need({"cmd": "add_midi_clip", "track": keys, "name": "Riff", "startBeats": 2, "lengthBeats": 4}, "clip")
        need({"cmd": "add_notes", "track": keys, "clip": "Riff", "notes": [
            {"note": 60, "start": 0, "length": 1, "velocity": 0.8},
            {"note": 64, "start": 1.5, "length": 1, "velocity": 0.8, "gain": [[0, 0], [1, -12]]},
            {"note": 67, "start": 3, "length": 1, "velocity": 0.8}]}, "notes")
        first = audio(sound)[0]
        riff = midi(keys)[0]
        both = [{"track": sound, "clip": first["id"]}, {"track": keys, "clip": riff["id"]}]
        state = edit("select", clips=both)
        check(len(state["selected"]) == 2 and state["clipboard"] == 0, "an audio and a MIDI clip picked")
        check(edit("copy")["clipboard"] == 2, "copied")

        state = edit("paste", track=sound, at=8.0)
        there = audio(sound)
        notes = midi(keys)
        check(len(there) == 2 and near(there[1]["start"], 8.0) and near(there[1]["duration"], first["duration"])
              and there[1]["source"] == str(tone), "the sound pasted at 8 s, on its track")
        check(len(notes) == 2 and near(notes[1]["startBeats"], 18.0) and len(notes[1]["notes"]) == 3,
              f"the notes a second after it, on the track under ({[clip['startBeats'] for clip in notes]})")
        check(len(state["selected"]) == 2 and {entry["clip"] for entry in state["selected"]} == {there[1]["id"], notes[1]["id"]},
              "the pasted clips are the ones picked")
        check(undo() and len(audio(sound)) == 1 and len(midi(keys)) == 1, "one undo takes both back")
        check(undo("redo") and len(audio(sound)) == 2 and len(midi(keys)) == 2, "one redo puts both back")

        # The order of the session: a device, a note, a clip; back in the reverse order.
        devices = len(need({"cmd": "list_parameters", "track": sound}, "parameters").get("parameters", []))
        need({"cmd": "insert_device", "track": sound, "key": "utilitaire"}, "device")
        need({"cmd": "add_notes", "track": keys, "clipId": riff["id"], "notes": [{"note": 72, "start": 2, "length": 0.5}]}, "note")
        edit("select", clips=[{"track": sound, "clip": first["id"]}])
        edit("delete")
        check(len(audio(sound)) == 1, "a clip deleted")
        check(undo() and len(audio(sound)) == 2, "undo: the clip first")
        check(undo() and len(midi(keys)[0]["notes"]) == 3, "then the note")
        undo()
        check(len(need({"cmd": "list_parameters", "track": sound}, "parameters").get("parameters", [])) == devices, "then the device")

        # Cut, and put back under the last track: the missing one is made.
        first = audio(sound)[0]
        riff = midi(keys)[0]
        edit("select", clips=[{"track": sound, "clip": first["id"]}, {"track": keys, "clip": riff["id"]}])
        edit("cut")
        check(len(audio(sound)) == 1 and len(midi(keys)) == 1, "cut: they are gone")
        before = need({"cmd": "status"}, "status")
        state = edit("paste", track=keys, at=0.0)
        after = need({"cmd": "status"}, "status")
        check(len(state["selected"]) == 2 and len(after["order"]) == len(before["order"]) + 1,
              f"pasted lower: a track was made for the second ({len(before['order'])} -> {len(after['order'])})")
        edit("delete")

        # Duplicated together: right after the whole selection.
        need({"cmd": "add_midi_clip", "track": keys, "name": "A", "startBeats": 40, "lengthBeats": 2}, "clip A")
        need({"cmd": "add_midi_clip", "track": keys, "name": "B", "startBeats": 44, "lengthBeats": 4}, "clip B")
        pair = [clip for clip in midi(keys) if clip["name"] in ("A", "B")]
        edit("select", clips=[{"track": keys, "clip": clip["id"]} for clip in pair])
        edit("duplicate")
        starts = [(clip["name"], clip["startBeats"]) for clip in midi(keys) if clip["name"] in ("A", "B")]
        check(starts == [("A", 40.0), ("B", 44.0), ("A", 48.0), ("B", 52.0)], f"duplicated with their gap ({starts})")
        check(undo() and len([clip for clip in midi(keys) if clip["name"] in ("A", "B")]) == 2, "undone")

        # Split at beat 2 of the clip: in the second note.
        riff = [clip for clip in midi(keys) if clip["name"] == "Riff"][0]
        origin = riff["startBeats"]
        edit("select", clips=[{"track": keys, "clip": riff["id"]}])
        whole = heard(keys)
        state = edit("split", at=(origin + 2.0) * 0.5)
        halves = [clip for clip in midi(keys) if clip["name"] == "Riff"]
        check(len(halves) == 2 and len(state["selected"]) == 2 and near(halves[0]["lengthBeats"], 2) and near(halves[1]["startBeats"], origin + 2)
              and near(halves[1]["lengthBeats"], 2), "split in two")
        left, right = (shown(clip) for clip in halves)
        check(halves[0]["id"] == riff["id"] and left == [(0, 1, 60), (1.5, 0.5, 64)] and right == [(0, 0.5, 64), (1, 1, 67)],
              f"the note across the cut sounds on both sides ({left}, {right})")
        where = origin + 2.0
        parts = sorted(part for start, length, note in whole for part in (
            [(start, round(where - start, 3), note), (where, round(start + length - where, 3), note)]
            if start < where < start + length else [(start, length, note)]))
        check(heard(keys) == parts, f"the song is the same, that note in two ({heard(keys)})")
        check(undo() and heard(keys) == whole, "undone: the clip as it was")

        # Its left edge in, then out again, past the start.
        edit("trim", edge="left", at=(origin + 2.0) * 0.5)
        clip = [clip for clip in midi(keys) if clip["name"] == "Riff"][0]
        check(near(clip["startBeats"], origin + 2) and near(clip["lengthBeats"], 2) and shown(clip) == [(0, 0.5, 64), (1, 1, 67)]
              and len(clip["notes"]) == 3, f"its left edge moved in: the notes stay in place, none lost ({clip['notes']})")
        edit("trim", edge="left", at=(origin - 1.0) * 0.5)
        clip = [clip for clip in midi(keys) if clip["name"] == "Riff"][0]
        check(near(clip["startBeats"], origin - 1) and near(clip["lengthBeats"], 5)
              and shown(clip) == [(1, 1, 60), (2.5, 1, 64), (4, 1, 67)], f"then out: all of them again, room before them ({shown(clip)})")
        edit("trim", edge="right", at=(origin + 3.0) * 0.5)
        clip = [clip for clip in midi(keys) if clip["name"] == "Riff"][0]
        check(near(clip["lengthBeats"], 4), "its right edge too")
        check(undo() and undo() and undo() and heard(keys) == whole, "three undos: the clip as it was")

        # A colour for an audio and a MIDI clip together.
        tone = need({"cmd": "list_audio_clips", "track": "tone"}, "clips")["clips"][0]["id"]
        picked = [{"track": "tone", "clip": tone}, {"track": keys, "clip": riff["id"]}]
        colours = lambda state: [clip["colour"] for clip in state["selected"]]
        former = colours(edit("select", clips=picked))
        painted = colours(edit("colour", index=7))
        check(len(set(painted)) == 1 and painted != former and undo() and colours(edit("status")) == former,
              f"both clips take a colour, one undo gives theirs back ({former}, {painted})")

        # A track removed comes back whole, in its place.
        order = [track["name"] for track in need({"cmd": "status"}, "status")["order"]]
        need({"cmd": "remove_track", "track": keys}, "remove")
        gone = [track["name"] for track in need({"cmd": "status"}, "status")["order"]]
        check(len(gone) == len(order) - 1 and undo() and heard(keys) == whole
              and [track["name"] for track in need({"cmd": "status"}, "status")["order"]] == order,
              f"a removed track undone: back in its place with its notes ({order}, {gone})")
        # A clip's own gain, a straight fall over it, cut in the middle: each
        # half keeps the whole fall, shifted under its edges. (Written in the
        # project: nothing draws one from here.)
        need({"cmd": "new_project"}, "new")
        need({"cmd": "add_midi_track", "name": "Fall"}, "track")
        need({"cmd": "add_midi_clip", "track": "Fall", "name": "Fall", "startBeats": 0, "lengthBeats": 8}, "clip")
        need({"cmd": "add_notes", "track": "Fall", "notes": [{"note": 60, "start": 0, "length": 8}]}, "notes")
        song = scratch / "fall.cydaw"
        need({"cmd": "save_project", "path": str(song)}, "save")

        def fall_clips(path: Path) -> list[dict]:
            found: list[dict] = []

            def walk(value) -> None:
                if isinstance(value, dict):
                    if value.get("name") == "Fall" and "notes" in value:
                        found.append(value)
                    for item in value.values():
                        walk(item)
                elif isinstance(value, list):
                    for item in value:
                        walk(item)

            document = json.loads(path.read_text(encoding="utf-8"))
            walk(document)
            fall_clips.document = document
            return found

        fall_clips(song)[0]["gainAutomation"] = [{"time": 0.0, "valueDb": 0.0}, {"time": 4.0, "valueDb": -40.0}]
        song.write_text(json.dumps(fall_clips.document), encoding="utf-8")
        need({"cmd": "open_project", "path": str(song)}, "open")
        edit("select", clips=[{"track": "Fall", "clip": midi("Fall")[0]["id"]}])
        edit("split", at=2.0)
        need({"cmd": "save_project", "path": str(song)}, "save")
        curves = [[(round(point["time"], 3), round(point["valueDb"], 2)) for point in clip["gainAutomation"]] for clip in fall_clips(song)]
        check(curves == [[(0.0, 0.0), (4.0, -40.0)], [(-2.0, 0.0), (2.0, -40.0)]], f"a clip's gain curve cut in two ({curves})")
        errors = need({"cmd": "status"}, "status").get("imguiErrorCount", 0)
        check(errors == 0, "no interface error")
    finally:
        if process.poll() is None:
            try:
                request({"cmd": "quit"})
                process.wait(timeout=20)
            except (OSError, subprocess.TimeoutExpired):
                process.kill()
                process.wait(timeout=10)
        shutil.rmtree(scratch, ignore_errors=True)
    print(f"{len(failures)} failures" if failures else "arrangement clipboard: all checks hold", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
