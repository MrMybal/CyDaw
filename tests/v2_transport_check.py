"""Where things are heard and where they are recorded, to the sample.

    python tests/v2_transport_check.py --exe "<CyDAW 2.exe>" [--port 47861]

The session plays into a loopback card (CYDAW_TEST_VIRTUAL_AUDIO=loopback: no
speaker; what goes out comes back in, late as a real card's is): what a track
records of it says when what was played was heard.

* A file's sounds are where they should be whatever its own rate (44.1, 48 and
  96 kHz), clips further along the song too.
* The song's position stays in the loop while it plays.
* A take lands exactly under what was played while it was recorded.
* A note played on the keyboard is not brought back to the card's blocks.
* A clip launched where the song has another tempo plays at that one, its
  loops on the song's bars; and goes on from the same beat when it changes.
* The clips of a scene, audio and MIDI, begin on the same bar.
* Notes recorded across a tempo change are on the beats they were heard on.
* A bus without clips, automation after the last clip: still there once reopened.
* Effects rest once nothing comes into them for long, and wake with the sound.
* Exports: WAV, FLAC, AIFF and Ogg, every rate and resolution; the same
  samples whether the tracks are rendered beside each other or in turn.
* A sound card pulled out stops the song and keeps the take; put back, it
  plays again.
* A project saved while one of its sounds is missing keeps it; a track taken
  away comes back.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import hashlib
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
port = 47861
RATE = 48_000


def request(command: dict) -> dict:
    return exchange(port, command, 60)


def need(cmd: str, **arguments) -> dict:
    answer = request({"cmd": cmd, **arguments})
    if not answer.get("ok"):
        raise RuntimeError(f"{cmd}: {answer.get('error')}")
    return answer.get("result") or {}


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def write_clicks(path: Path, rate: int, seconds: float, at: tuple[float, ...], width: int = 8) -> None:
    samples = [0] * int(seconds * rate)
    for time_ in at:
        first = round(time_ * rate)
        samples[first:first + width] = [20_000] * width
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(rate)
        out.writeframes(struct.pack(f"<{len(samples)}h", *samples))


def read_wav(path: Path) -> tuple[int, int, list[float]]:
    """Rate, bits, the first channel (PCM or floating point, plain or extensible)."""
    data = path.read_bytes()
    at, form, sound = 12, None, b""
    while at + 8 <= len(data):
        name, size = data[at:at + 4], struct.unpack("<I", data[at + 4:at + 8])[0]
        if name == b"fmt ":
            form = data[at + 8:at + 8 + size]
        elif name == b"data":
            sound = data[at + 8:at + 8 + size]
        at += 8 + size + (size & 1)
    assert form is not None, path
    tag, channels, rate, _, block, bits = struct.unpack("<HHIIHH", form[:16])
    if tag == 0xFFFE:
        tag = struct.unpack("<H", form[24:26])[0]
    if tag == 3:
        return rate, bits, [value[0] for value in struct.iter_unpack(f"<{channels}f", sound)]
    width, scale = bits // 8, float(1 << (bits - 1))
    return rate, bits, [int.from_bytes(sound[i:i + width], "little", signed=True) / scale for i in range(0, len(sound), block)]


def onsets(samples: list[float], rate: int, part: float = 0.4, apart: float = 0.05) -> list[int]:
    """Where a sound begins: over `part` of the top after `apart` seconds under it."""
    top = max((abs(value) for value in samples), default=0.0)
    found, last = [], -(10 ** 9)
    if top <= 0.0:
        return found
    for index, value in enumerate(samples):
        if abs(value) > top * part:
            if index - last > rate * apart:
                found.append(index)
            last = index
    return found


def render(path: Path, seconds: float, **arguments) -> dict:
    path.unlink(missing_ok=True)
    return need("render_arrangement", path=str(path), to=seconds, **arguments)


def position() -> float:
    status = need("status")
    status = status.get("transport", status)
    return status.get("positionSeconds", status.get("position", 0.0))


def newest_take(folder: Path) -> Path:
    return max((folder / "recordings").glob("*.wav"), key=lambda path: path.stat().st_mtime)


def places(work: Path) -> None:
    for rate in (44_100, 48_000, 96_000):
        source = work / f"clicks-{rate}.wav"
        write_clicks(source, rate, 4.0, (0.0, 1.0, 3.0), 20)
        need("new_project")
        need("add_audio_track", file=str(source))
        need("add_audio_clip", track=0, file=str(source), start=6.0)
        out = work / "places.wav"
        render(out, 10.0)
        found = onsets(read_wav(out)[2], RATE)
        wanted = [round(at * RATE) for at in (0.0, 1.0, 3.0, 6.0, 7.0, 9.0)]
        # (Another rate is resampled: a click's rise begins a little before it.)
        check(len(found) == len(wanted) and all(abs(a - b) <= (0 if rate == RATE else 24) for a, b in zip(found, wanted)),
              f"a {rate} Hz file's sounds are at their places ({found})")


def looping(work: Path) -> None:
    for kind in ("audio", "midi", "both"):
        need("new_project")
        if kind != "midi":
            need("add_audio_track", file=str(work / "clicks-48000.wav"))
        if kind != "audio":
            need("add_midi_track", name="M")
            need("add_midi_clip", track="M", start=0, length=16)
        need("set_loop", start=0.5, end=1.0, enabled=True)
        need("transport", action="play")
        seen = []
        for _ in range(12):
            time.sleep(0.13)
            seen.append(position())
        need("transport", action="stop")
        check(all(-0.001 <= at <= 1.0 + 0.001 for at in seen) and max(seen) - min(seen) > 0.1,
              f"the position stays in the loop ({kind}: {min(seen):.3f} to {max(seen):.3f})")


def takes(work: Path, folder: Path) -> None:
    need("new_project")
    need("save_project", path=str(folder / "takes.cydaw"))
    source = work / "played.wav"
    at = (0.5, 1.0, 1.7, 2.3)
    write_clicks(source, RATE, 3.0, at)
    need("add_audio_track", file=str(source))
    need("add_audio_track", file=str(source))
    need("remove_clip", track=1, clipId=need("list_audio_clips", track=1)["clips"][0]["id"])
    need("arm", track=1, on=True)
    need("record", mode="audio", action="start")
    time.sleep(3.0)
    need("record", mode="audio", action="stop")
    clip = need("list_audio_clips", track=1)["clips"][0]
    rate, _, samples = read_wav(newest_take(folder))
    # Where the file's clicks are heard once the take is played.
    heard = [index + round((clip["start"] - clip["offset"]) * rate) for index in onsets(samples, rate)]
    check(heard == [round(time_ * RATE) for time_ in at], f"a take lands under what was played ({heard})")

    need("new_project")
    need("add_midi_track", name="K")
    need("set_tempo", bpm=120)
    need("arm", track="K", on=True)
    need("record", mode="midi", action="start")
    time.sleep(0.4)
    for index in range(8):
        need("play_midi_note", note=60 + index, on=True)
        time.sleep(0.05 + 0.0037 * index)
        need("play_midi_note", note=60 + index, on=False)
    need("record", mode="midi", action="stop")
    notes = [note for part in need("list_notes", track="K")["clips"] for note in part["notes"]]
    # 120 to the minute: a beat is 24000 frames; the card's blocks 256.
    odd = sum(1 for note in notes if abs(note["start"] * 24_000 / 256 - round(note["start"] * 24_000 / 256)) > 0.02)
    check(len(notes) == 8 and odd >= 5, f"notes are recorded when they are played, not at the block ({odd} of {len(notes)} off it)")


def launched(work: Path, folder: Path) -> None:
    """120 to the minute for two bars (4 s), then 90 (a bar: 2.6667 s), then 150."""
    need("new_project")
    need("save_project", path=str(folder / "launched.cydaw"))
    need("set_tempo", bpm=120)
    need("tempo_map", points=[{"beat": 8, "bpm": 90}, {"beat": 16, "bpm": 150}])
    need("add_midi_track", name="Kick", instrument="kick-instrument")
    need("add_midi_clip", track="Kick", scene=0, name="beat")
    need("add_notes", track="Kick", clip="beat", notes=[{"note": 36, "start": beat, "length": 0.25, "velocity": 1.0} for beat in range(4)])
    need("set_midi_clip", track="Kick", clip="beat", lengthBeats=4, looping=True)
    write_clicks(work / "silence.wav", RATE, 0.5, ())
    need("add_audio_track", file=str(work / "silence.wav"))
    listener = next(track["name"] for track in need("status")["audioTracks"])
    need("remove_clip", track=listener, clipId=need("list_audio_clips", track=listener)["clips"][0]["id"])
    need("arm", track=listener, on=True)
    need("transport", position=4.1)
    need("record", mode="audio", action="start")
    need("launch_scene", scene=0)
    time.sleep(8.2)
    need("record", mode="audio", action="stop")
    need("stop_launcher")
    clip = need("list_audio_clips", track=listener)["clips"][0]
    rate, _, samples = read_wav(newest_take(folder))
    heard = [index / rate + clip["start"] - clip["offset"] for index in onsets(samples, rate, 0.75, 0.12)]
    beat = 60.0 / 90.0
    # From the bar after 4.1 s on; the tempo's change at beat 16 is at 9.3333 s.
    slow = [4.0 + beat * index for index in range(4, 8)]
    fast = [4.0 + beat * 8 + 0.4 * index for index in range(0, 6)]  # into the loop's next turn
    wanted = slow + fast
    late = [at - want for at, want in zip(heard, wanted)]
    print("     beats heard:", [round(at, 4) for at in heard], flush=True)
    check(len(heard) >= len(wanted) and max(abs(value - late[0]) for value in late[:4]) < 0.001,
          "a launched clip plays at the tempo where the song is")
    check(len(heard) >= len(wanted) and max(abs(value - late[0]) for value in late[4:]) < 0.002,
          f"it goes on from the same beat when the tempo changes ({max((abs(value - late[0]) for value in late), default=9) * 1000:.2f} ms)")


def exports(work: Path) -> None:
    need("new_project")
    need("add_audio_track", file=str(work / "clicks-48000.wav"))
    for name, rate, bits in (("a.wav", 44_100, 16), ("b.wav", 48_000, 24), ("c.wav", 96_000, 32), ("d.wav", 192_000, 24),
                             ("e.flac", 48_000, 24), ("f.flac", 44_100, 16), ("g.aiff", 48_000, 24), ("h.ogg", 48_000, 24)):
        out = work / name
        told = render(out, 3.5, sampleRate=rate, bitsPerSample=bits)
        right = told["state"] == "completed" and told["sampleRate"] == rate and out.stat().st_size > 1_000
        if out.suffix == ".wav":
            got_rate, got_bits, samples = read_wav(out)
            clicks = onsets(samples, got_rate)
            right = right and (got_rate, got_bits, len(samples)) == (rate, bits, round(3.5 * rate)) and len(clicks) == 3 \
                and all(abs(a - b * rate) <= rate * 0.0006 for a, b in zip(clicks, (0.0, 1.0, 3.0)))
        check(right, f"an export as {out.suffix[1:]}, {rate} Hz, {bits} bits")
    for wrong in ({"sampleRate": 12_345}, {"bitsPerSample": 12}):
        check(not request({"cmd": "render_arrangement", "path": str(work / "wrong.wav"), "to": 1, **wrong})["ok"],
              f"an export that cannot be made is refused ({wrong})")


def together(work: Path) -> None:
    """In sessions of their own: what is random in a voice is drawn anew by each render."""
    need("new_project")
    for index in range(10):
        name = need("add_midi_track", name=f"T{index}", instrument="opale-instrument")["name"]
        need("add_notes", track=name, clip="c", lengthBeats=8,
             notes=[{"note": 45 + index + step, "start": step * 0.5, "length": 0.9, "velocity": 0.6} for step in range(12)])
    out = work / "together.wav"
    render(out, 5.0)
    print("     threads:", need("audio_settings")["renderThreads"], flush=True)
    results.append(hashlib.sha256(out.read_bytes()).hexdigest())


results: list[str] = []


def resting(work: Path) -> None:
    """Effects nothing comes into stop working, and are there at once when something does."""
    source = work / "late.wav"
    write_clicks(source, RATE, 27.0, (0.5, 26.0))
    need("new_project")
    need("add_audio_track", file=str(source))
    need("insert_device", track=0, key="reverb")
    need("transport", action="play")
    time.sleep(3.0)
    awake = need("audio_settings")["chainsResting"]
    time.sleep(22.5)
    asleep = need("audio_settings")["chainsResting"]
    time.sleep(1.2)
    again = need("audio_settings")["chainsResting"]
    need("transport", action="stop")
    # The project's own empty track rests too, and goes on resting.
    check(awake == 0 and asleep >= 1 and again == asleep - 1, f"effects rest while nothing comes in, and wake ({awake}, {asleep}, {again})")


def turns(work: Path) -> None:
    """A clip of the arrangement longer than its loop goes round it."""
    need("new_project")
    need("set_tempo", bpm=120)
    need("add_midi_track", name="Kick", instrument="kick-instrument")
    need("add_midi_clip", track="Kick", name="round", startBeats=2)
    # The one at 4.5 is past the loop's end: not heard.
    need("add_notes", track="Kick", clip="round", notes=[{"note": 36, "start": beat, "length": 0.25, "velocity": 1.0} for beat in (0, 1, 4.5)])
    need("set_midi_clip", track="Kick", clip="round", lengthBeats=8, loopStartBeats=1, loopEndBeats=3, looping=True)
    file = work / "turns.wav"
    render(file, 6.0)
    rate, _, samples = read_wav(file)
    heard = [index / rate for index in onsets(samples, rate, 0.6, 0.12)]
    wanted = [1.0 + beat / 2 for beat in (0, 1, 3, 5, 7)]
    print("     turns heard:", [round(at, 3) for at in heard], flush=True)
    check(len(heard) == len(wanted) and all(abs(at - want) < 0.01 for at, want in zip(heard, wanted)),
          "a clip of the arrangement goes round its loop until its end")
    need("set_midi_clip", track="Kick", clip="round", lengthBeats=8, loopStartBeats=1, loopEndBeats=3, looping=False)
    render(file, 6.0)
    rate, _, samples = read_wav(file)
    heard = [index / rate for index in onsets(samples, rate, 0.6, 0.12)]
    check(len(heard) == 3 and abs(heard[2] - 3.25) < 0.01, f"not looping, it plays through once ({[round(at, 3) for at in heard]})")


def scene(work: Path, folder: Path) -> None:
    """A scene's audio and MIDI clips, launched while the song plays, begin on the same bar."""
    source = work / "later.wav"
    write_clicks(source, RATE, 2.0, (1.0,))
    need("new_project")
    need("save_project", path=str(folder / "scene.cydaw"))
    need("set_tempo", bpm=120)
    need("add_midi_track", name="Kick", instrument="kick-instrument")
    need("add_midi_clip", track="Kick", scene=0, name="beat")
    need("add_notes", track="Kick", clip="beat", notes=[{"note": 36, "start": 0, "length": 0.25, "velocity": 1.0}])
    need("set_midi_clip", track="Kick", clip="beat", lengthBeats=4, looping=True)
    write_clicks(work / "listener.wav", RATE, 0.5, ())
    clicks = need("add_audio_track", file=str(source))["name"]
    listener = need("add_audio_track", file=str(work / "listener.wav"))["name"]
    for name in (clicks, listener):
        need("remove_clip", track=name, clipId=need("list_audio_clips", track=name)["clips"][0]["id"])
    need("add_audio_clip", track=clicks, scene=0, file=str(source))
    need("arm", track=listener, on=True)
    need("record", mode="audio", action="start")
    time.sleep(0.7)
    need("launch_scene", scene=0)
    time.sleep(5.0)
    need("record", mode="audio", action="stop")
    need("stop_launcher")
    clip = need("list_audio_clips", track=listener)["clips"][0]
    rate, _, samples = read_wav(newest_take(folder))
    heard = [index / rate + clip["start"] - clip["offset"] for index in onsets(samples, rate, 0.3, 0.1)]
    print("     heard:", [round(at, 4) for at in heard], flush=True)
    # The kick on the bar at 2 s, the click a second after it.
    check(len(heard) >= 3 and abs(heard[0] - 2.0) < 0.004 and abs(heard[1] - heard[0] - 1.0) < 0.004
          and abs(heard[2] - heard[0] - 2.0) < 0.001, "the clips of a scene begin together, on the next bar")


def glides(work: Path, folder: Path) -> None:
    """A fader, a pan, a send, a mute moved while a steady tone plays: no
    click, that is no sample far from where the two before lead a sine."""
    need("new_project")
    need("save_project", path=str(folder / "glides.cydaw"))
    need("set_tempo", bpm=120)
    source = work / "steady.wav"
    turn = 2 * math.pi * 440.0 / RATE
    with wave.open(str(source), "wb") as out:
        out.setnchannels(2)
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes(b"".join(struct.pack("<hh", *(2 * [round(8000 * math.sin(turn * index))])) for index in range(RATE * 12)))
    need("add_audio_track", file=str(source))
    tone = need("status")["audioTracks"][0]["name"]
    bus = need("add_bus_track", name="Bus").get("name", "Bus")
    write_clicks(work / "silence.wav", RATE, 0.5, ())
    listener = need("add_audio_track", file=str(work / "silence.wav")).get("name", "silence")
    need("remove_clip", track=listener, clipId=need("list_audio_clips", track=listener)["clips"][0]["id"])
    need("arm", track=listener, on=True)
    need("transport", position=0.5)
    need("record", mode="audio", action="start")
    time.sleep(0.8)
    for step in range(24):
        kind = step % 4
        if kind == 0:
            need("set_track", track=tone, gainDb=-18.0 if step % 8 == 0 else 0.0)
        elif kind == 1:
            need("set_track", track=tone, pan=-0.9 if step % 8 == 1 else 0.4)
        elif kind == 2:
            need("routing", track=tone, outputs=[{"destination": "master"}, {"destination": bus, "gainDb": -40.0 if step % 8 == 2 else 3.0}])
        else:
            need("set_track", track=tone, muted=step % 8 == 3)
        time.sleep(0.09)
    need("record", mode="audio", action="stop")
    rate, _, samples = read_wav(newest_take(folder))
    lead = 2 * math.cos(turn)
    odd = [(abs(samples[i] - lead * samples[i - 1] + samples[i - 2]), i) for i in range(2, len(samples))]
    # (Where the recording joins the tone: nothing that was moved.)
    begins = next((index for index, sample in enumerate(samples) if abs(sample) > 0.01), 0)
    worst, where = max(value for value in odd if value[1] > begins + rate // 10)
    loud = max(abs(sample) for sample in samples)
    print(f"     loudest {loud:.3f}, furthest from a sine {worst:.4f} at {where / rate:.3f} s", flush=True)
    check(loud > 0.1 and worst < 0.02, "faders, pans, sends and mutes move without a click")


def tempotake() -> None:
    """Notes recorded across a tempo change fall on the beats they were heard on."""
    need("new_project")
    need("set_tempo", bpm=120)
    need("tempo_map", points=[{"beat": 4, "bpm": 60}])
    need("add_midi_track", name="K")
    need("arm", track="K", on=True)
    need("record", mode="midi", action="start")
    time.sleep(0.5)
    begun, pressed, answered = time.perf_counter(), [], []
    for index in range(7):
        while time.perf_counter() < begun + index * 0.5:
            time.sleep(0.001)
        pressed.append(time.perf_counter())
        need("play_midi_note", note=60 + index, on=True)
        answered.append(time.perf_counter())
        time.sleep(0.05)
        need("play_midi_note", note=60 + index, on=False)
    need("record", mode="midi", action="stop")
    clips = need("list_notes", track="K")["clips"]
    beats = sorted(note["start"] + part.get("startBeats", part.get("start", 0.0)) for part in clips for note in part["notes"])
    seconds = [beat * 0.5 if beat < 4 else 2.0 + (beat - 4) for beat in beats]
    # Each was played between the moment it was asked for and the answer (a busy
    # computer takes its time): one start of the song has to suit them all.
    earliest = max((asked - at for at, asked in zip(seconds, pressed)), default=9)
    latest = min((said - at for at, said in zip(seconds, answered)), default=0)
    print("     beats:", [round(beat, 3) for beat in beats], "answers within",
          round(max(said - asked for asked, said in zip(pressed, answered)) * 1000), "ms", flush=True)
    check(len(beats) == 7 and beats[-1] > 4.5 and earliest - latest < 0.02,
          f"notes played across a tempo change are on their beats (within {max(0.0, earliest - latest) * 1000:.0f} ms)")


def reopened(work: Path, folder: Path) -> None:
    need("new_project")
    need("add_audio_track", file=str(work / "clicks-48000.wav"))
    need("add_bus_track", name="Bus")
    listed = [track["name"] for track in need("status")["audioTracks"]]
    first = listed[0]
    need("add_automation", track=first, points=[{"time": 1.0, "valueDb": -6.0}, {"time": 90.0, "valueDb": -12.0}])
    clips = {name: len(need("list_audio_clips", track=name)["clips"]) for name in listed}
    points = need("list_automation", track=first)["list"]
    file = folder / "reopened.cydaw"
    need("save_project", path=str(file))
    need("new_project")
    need("open_project", path=str(file))
    again = [track["name"] for track in need("status")["audioTracks"]]
    check(again == listed and {name: len(need("list_audio_clips", track=name)["clips"]) for name in again} == clips
          and clips["Bus"] == 0, f"a bus without clips comes back as it was ({clips})")
    check(need("list_automation", track=first)["list"] == points and len(points) == 2 and points[-1]["time"] == 90.0,
          "automation after the last clip is kept")


def unplugged(work: Path, folder: Path) -> None:
    need("new_project")
    need("save_project", path=str(folder / "unplugged.cydaw"))
    need("add_audio_track", file=str(work / "clicks-48000.wav"))
    need("add_audio_track", file=str(work / "clicks-48000.wav"))
    need("remove_clip", track=1, clipId=need("list_audio_clips", track=1)["clips"][0]["id"])
    need("arm", track=1, on=True)
    need("record", mode="audio", action="start")
    time.sleep(1.5)
    pulled.write_text("out")
    end = time.monotonic() + 10
    while not need("audio_settings").get("lostDevice") and time.monotonic() < end:
        time.sleep(0.1)
    settings = need("audio_settings")
    clips = need("list_audio_clips", track=1)["clips"]
    check(bool(settings.get("lostDevice")) and not need("status")["playing"], "a card pulled out is said, the song stops")
    check(len(clips) == 1 and clips[0]["duration"] > 0.8, "what was recorded until then is kept")
    pulled.unlink()
    end = time.monotonic() + 15
    while need("audio_settings").get("lostDevice") and time.monotonic() < end:
        time.sleep(0.2)
    need("transport", action="play", position=0.0)
    time.sleep(0.6)
    moved = position()
    need("transport", action="stop")
    check(not need("audio_settings").get("lostDevice") and moved > 0.2, f"put back, it plays again ({moved:.2f} s)")


pulled = Path()


def kept(work: Path, folder: Path) -> None:
    source = folder / "kept.wav"
    write_clicks(source, RATE, 2.0, (0.5,))
    need("new_project")
    need("add_audio_track", file=str(source))
    project = folder / "kept.cydaw"
    need("save_project", path=str(project))
    need("new_project")
    aside = folder / "aside.wav"
    move(source, aside)
    need("open_project", path=str(project))
    wait_open()
    check(len(need("missing_files")["audio"]) == 1, "a missing sound is said")
    need("save_project", path=str(project))
    need("new_project")
    move(aside, source)
    need("open_project", path=str(project))
    wait_open()
    check(need("missing_files")["audio"] == [] and len(need("list_audio_clips", track=0)["clips"]) == 1,
          "a project saved while a sound is missing keeps its clip")
    before = need("list_audio_clips", track=0)
    need("remove_track", track=0)
    gone = need("status")["audioTracks"] == []
    need("undo")
    check(gone and need("list_audio_clips", track=0)["clips"][0]["source"] == before["clips"][0]["source"],
          "a track taken away comes back")


def move(source: Path, to: Path) -> None:
    # (What reads the file ahead lets it go a moment after its track.)
    for _ in range(50):
        try:
            source.rename(to)
            return
        except PermissionError:
            time.sleep(0.1)
    source.rename(to)


def wait_open() -> None:
    end = time.monotonic() + 30
    while need("status").get("opening") and time.monotonic() < end:
        time.sleep(0.05)


def session(exe: Path, work: Path, environment: dict, steps) -> None:
    global port
    port = free_port(port)
    # (No speaker: the card is the loopback one. Not --silent, whose master
    # at -60 dB leaves nothing to record.)
    process = subprocess.Popen([str(exe), f"--control-port={port}", "--hidden"], env=environment, stdin=subprocess.DEVNULL,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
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
        for step in steps:
            step()
    finally:
        try:
            request({"cmd": "quit"})
            process.wait(20)
        except Exception:
            process.kill()


def main() -> int:
    global port, pulled
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=port)
    parser.add_argument("--only", default="", help="places,looping,takes,launched,scene,tempotake,turns,glides,reopened,exports,resting,unplugged,together,kept")
    options = parser.parse_args()
    port = options.port
    exe = Path(options.exe).resolve()
    work = Path(tempfile.mkdtemp(prefix="cydaw-transport-"))
    folder = work / "project"
    folder.mkdir()
    for name in ("Roaming", "Local", "Temp"):
        (work / name).mkdir()
    environment = dict(os.environ, APPDATA=str(work / "Roaming"), LOCALAPPDATA=str(work / "Local"), TEMP=str(work / "Temp"),
                       TMP=str(work / "Temp"), CYDAW_TEST_VIRTUAL_AUDIO="loopback", CYDAW_NO_RECOVERY="1",
                       CYDAW_LOCATIONS_FILE=str(work / "locations.json"), CYDAW_TEST_CARD_OUT=str(work / "card-out"))
    pulled = work / "card-out"
    environment.pop("CYDAW_CONTROL_TOKEN", None)
    steps = {"places": lambda: places(work), "looping": lambda: looping(work), "takes": lambda: takes(work, folder),
             "launched": lambda: launched(work, folder), "scene": lambda: scene(work, folder),
             "exports": lambda: exports(work), "resting": lambda: resting(work), "unplugged": lambda: unplugged(work, folder),
             "tempotake": tempotake, "turns": lambda: turns(work), "glides": lambda: glides(work, folder), "reopened": lambda: reopened(work, folder),
             "kept": lambda: kept(work, folder)}
    wanted = [name for name in options.only.split(",") if name] or [*steps, "together"]
    try:
        for name in ("looping", "exports", "unplugged", "reopened"):
            if name in wanted and "places" not in wanted:
                write_clicks(work / "clicks-48000.wav", RATE, 4.0, (0.0, 1.0, 3.0), 20)
        if chosen := [steps[name] for name in wanted if name in steps]:
            session(exe, work, environment, chosen)
        if "together" in wanted:
            for parallel in (True, False):
                session(exe, work, environment,
                        [lambda on=parallel: need("set_audio_device", parallelRendering=on), lambda: together(work)])
            check(len(results) == 2 and results[0] == results[1], "the same samples, the tracks beside each other or in turn")
    except Exception as error:  # noqa: BLE001 - a test says what stopped it
        failures.append(str(error))
        print("FAIL", error, flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"{len(failures)} failure(s)", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
