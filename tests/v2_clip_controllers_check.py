"""A MIDI clip's controllers (modulation, expression, pedals, bend, pressure).

    python tests/v2_clip_controllers_check.py --exe "<CyDAW 2.exe>" [--port 47996]

Hidden and silent; the MIDI ports are made up, the sound card is the loopback
one: nothing of the machine is opened.

* Its lanes, by name: set, read, refused elsewhere; a pedal is steps.
* What leaves by a MIDI port: a line's values in order, before the notes they
  are at the time of; a pedal down and up; between two clips; stopped in the
  middle, the pedal comes up and the bend goes back.
* A launcher clip's too.
* What a CyDAW instrument does with them: CC 11 its level, a bend its pitch, the
  pedal holds its notes; an SFZ that reads CC 11 does with it what it says.
* Recorded from a keyboard: few points, the right values, one step back;
  overdubbed, what is outside is as it was.
* In a MIDI file, there and back; saved with the project.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import math
import struct
import sys
import time
import wave
from pathlib import Path

from hidden_session import HiddenSession

failures: list[str] = []
RATE = 48_000
KEYS, OUT = "Sim Keys", "Sim Out"


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def write_sine(path: Path, hertz: float, seconds: float) -> None:
    with wave.open(str(path), "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(RATE)
        file.writeframes(b"".join(struct.pack("<h", int(9000 * math.sin(2 * math.pi * hertz * n / RATE))) for n in range(int(seconds * RATE))))


class Sound:
    """The left channel of a rendered file."""

    def __init__(self, path: Path) -> None:
        with wave.open(str(path), "rb") as file:
            channels, width, self.rate = file.getnchannels(), file.getsampwidth(), file.getframerate()
            data = file.readframes(file.getnframes())
        step = channels * width
        self.samples = [int.from_bytes(data[at:at + width], "little", signed=True) / (1 << (8 * width - 1)) for at in range(0, len(data), step)]

    def part(self, start: float, end: float) -> list[float]:
        return self.samples[int(start * self.rate):int(end * self.rate)]

    def level(self, start: float, end: float) -> float:
        part = self.part(start, end)
        return 10 * math.log10(max(1e-12, sum(value * value for value in part) / max(1, len(part))))

    def hertz(self, start: float, end: float) -> float:
        part = self.part(start, end)
        ups = [n + part[n] / (part[n] - part[n + 1]) for n in range(len(part) - 1) if part[n] < 0 <= part[n + 1]]
        return self.rate * (len(ups) - 1) / (ups[-1] - ups[0]) if len(ups) > 2 else 0.0


def value_at(points: list, beat: float) -> float:
    """A lane's value: lines and steps."""
    before = [point for point in points if point[0] <= beat]
    after = [point for point in points if point[0] > beat]
    if not before:
        return points[0][1]
    if not after or (len(before[-1]) > 2 and before[-1][2] == 5):
        return before[-1][1]
    a, b = before[-1], after[0]
    return a[1] + (b[1] - a[1]) * (beat - a[0]) / (b[0] - a[0])


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=47996)
    options = parser.parse_args()
    s = HiddenSession(options.exe, options.port, f"{KEYS};{OUT}")

    def lanes(track: str, clip: str, **fields) -> dict:
        return s.need("clip_lanes", track=track, clip=clip, **fields)["lanes"]

    def quiet(seconds: float = 0.3) -> None:
        count = -1
        while count != (count := len(s.sent(OUT))):
            time.sleep(seconds)
        s.port_does(OUT, forget=True)

    def play(seconds: float, position: float = 0.0) -> list[tuple[float, str]]:
        """What leaves by the port from there on, once stopped too."""
        quiet()
        s.need("transport", position=position)
        s.need("transport", action="play")
        time.sleep(seconds)
        s.need("transport", action="stop")
        time.sleep(0.4)
        return s.sent(OUT)

    rendered = 0

    def render(seconds: float) -> Sound:
        nonlocal rendered
        rendered += 1
        path = s.work / f"render-{rendered}.wav"
        s.need("render_arrangement", path=str(path), **{"from": 0.0, "to": seconds})
        return Sound(path)

    try:
        s.need("set_tempo", bpm=120)

        # ---- The lanes ----
        s.need("add_midi_track", name="Out", instrument="opale-instrument")
        s.need("insert_device", track="Out", key="external-synth")
        s.need("external_synth", track="Out", action="set", port=OUT, channel=1)
        s.need("add_midi_clip", track="Out", name="Swell", startBeats=0, lengthBeats=4)
        s.need("add_notes", track="Out", clip="Swell", notes=[{"note": 60, "start": 2.0, "length": 1.0, "velocity": 0.8}])
        given = {"cc.1": [[0, 0], [2, 127]], "cc.64": [[0, 0], [0.5, 127], [1.5, 0]], "pitchbend": [[0, 0], [1, 1], [2, 0]], "pressure": [[0, 0], [4, 90]]}
        kept = lanes("Out", "Swell", lanes=given)
        check(set(kept) == set(given) and all(point[2] == 5 for point in kept["cc.64"]) and len(kept["cc.1"][0]) == 2,
              f"a clip takes its controllers, the pedal's points are steps ({kept.get('cc.64')})")
        check(lanes("Out", "Swell") == kept, "read again, they are the same")
        for name in ("cc.120", "cc.01", "cc.x", "bend"):
            check("no value" in s.refused("clip_lanes", track="Out", clip="Swell", lanes={name: [[0, 1]]}), f"\"{name}\" is refused")
        put = lanes("Out", "Swell", lanes={"cc.7": [[0, 300], [1, -5]]})["cc.7"]
        check([point[1] for point in put] == [127, 0], "a value past its range stays in it")
        lanes("Out", "Swell", lanes={"cc.7": []})

        # ---- Out of a port ----
        said = play(2.6)
        wheel = [int(data.split()[2], 16) for _, data in said if data.startswith("b0 01")]
        check(len(wheel) > 60 and wheel == sorted(wheel) and wheel[-1] == 127, f"a line leaves as its values, in order ({len(wheel)}, up to {wheel[-1:]})")
        order = [data for _, data in said]
        note = next((n for n, data in enumerate(order) if data.startswith("90 3c")), -1)
        top = next((n for n, data in enumerate(order) if data == "b0 01 7f"), 10 ** 6)
        check(0 <= top < note, "a value at the time of a note is there before it")

        rise = next((at for at, data in said if data == "90 3c 66" or data.startswith("90 3c")), 0.0) - next((at for at, data in said if data.startswith("b0 01")), 0.0)
        check(850.0 < rise < 1100.0, f"in the song's time ({rise:.0f} ms from its first value to the note, a second after)")
        pedal = [(at, data) for at, data in said if data.startswith("b0 40")]
        held = pedal[2][0] - pedal[1][0] if len(pedal) > 2 else 0.0
        check([data for _, data in pedal[:3]] == ["b0 40 00", "b0 40 7f", "b0 40 00"] and 400.0 < held < 600.0, f"a pedal goes down, then up ({held:.0f} ms)")
        bends = [int(data.split()[1], 16) | int(data.split()[2], 16) << 7 for _, data in said if data.startswith("e0")]
        check(60 < len(bends) < 260 and max(bends) == 16383 and bends[-1] == 8192, f"a bend goes up and comes back, without filling the cable ({len(bends)} values)")
        check(any(data.startswith("d0") for data in order) and order[-1:] != [] and [d for d in order if d.startswith("d0")][-1] == "d0 00",
              "the pressure too, let go at the end")

        # Stopped in the middle.
        s.need("clip_lanes", track="Out", clip="Swell", lanes={"cc.64": [[0, 127]], "pitchbend": [[0, 0.5]], "pressure": []})
        order = [data for _, data in play(0.5)]
        check([d for d in order if d.startswith("b0 40")][-1:] == ["b0 40 00"] and [d for d in order if d.startswith("e0")][-1:] == ["e0 00 40"],
              "stopped in the middle, the pedal comes up and the bend goes back")
        # From the middle: what they are there.
        order = [data for _, data in play(0.3, 0.5)]
        first = next((int(data.split()[2], 16) for data in order if data.startswith("b0 01")), -1)
        check(60 <= first <= 70 and "b0 40 7f" in order, f"started from the middle, they are what they are there ({first})")

        # Two clips, and nothing between.
        s.need("add_midi_clip", track="Out", name="After", startBeats=6, lengthBeats=2)
        s.need("clip_lanes", track="Out", clip="After", lanes={"cc.1": [[0, 30]]})
        said = play(3.6)
        values = [(at, int(data.split()[2], 16)) for at, data in said if data.startswith("b0 01")]
        jump = [(at, value) for at, value in values if value == 30]
        check(values[-1][1] == 30 and bool(jump) and max(value for _, value in values) == 127, "between two clips the wheel stays, then the next one's value")
        ups = [at for at, data in said if data == "b0 40 00"]
        downs = [at for at, data in said if data == "b0 40 7f"]
        check(bool(ups) and bool(downs) and 1900.0 < ups[0] - downs[0] < 2100.0, "a pedal held to the end of its clip comes up there")
        s.need("remove_clip", track="Out", clip="After")

        # Its loop, and the launcher.
        s.need("clip_lanes", track="Out", clip="Swell", lanes={"cc.64": [], "pitchbend": [], "cc.1": [[0, 0], [1, 100]]})
        s.need("set_midi_clip", track="Out", clip="Swell", lengthBeats=4, looping=True, loopStartBeats=0, loopEndBeats=1)
        values = [int(data.split()[2], 16) for _, data in play(2.3) if data.startswith("b0 01")]
        falls = sum(1 for a, b in zip(values, values[1:]) if b < a - 50)
        check(falls == 3, f"they turn with the clip's loop ({falls} times over)")
        s.need("add_midi_clip", track="Out", name="Slot", scene=0, lengthBeats=2)
        s.need("add_notes", track="Out", clip="Slot", notes=[{"note": 62, "start": 0, "length": 1, "velocity": 0.8}])
        s.need("clip_lanes", track="Out", scene=0, lanes={"cc.11": [[0, 20], [1, 90]], "cc.64": [[0, 127]]})
        quiet()
        s.need("set_launch_quantization", quantization="none") if not s.refused("set_launch_quantization", quantization="none") else None
        s.need("launch_clip", track="Out", clip="Slot")
        s.until(lambda: any(data.startswith("b0 0b 5a") for _, data in s.sent(OUT)), 6)
        s.need("stop_launcher")
        s.need("transport", action="stop")
        time.sleep(0.4)
        order = [data for _, data in s.sent(OUT)]
        check("b0 0b 5a" in order and "b0 40 7f" in order and [d for d in order if d.startswith("b0 40")][-1] == "b0 40 00",
              "a launcher clip sends its own, and lets the pedal go when it stops")

        # ---- In a CyDAW instrument ----
        s.need("new_project")
        s.need("set_tempo", bpm=120)
        write_sine(s.work / "sine.wav", 440.0, 6.0)
        (s.work / "sine.sfz").write_text("<region> sample=sine.wav pitch_keycenter=69 lokey=0 hikey=127 ampeg_release=0.01\n", encoding="utf-8")
        keys = s.need("load_sampler", file=str(s.work / "sine.sfz"))["track"]
        s.need("sampler_status", track=keys, wait=30)
        for clip in s.need("list_notes", track=keys)["clips"]:
            s.need("remove_clip", track=keys, clip=clip["name"])
        s.need("add_midi_clip", track=keys, name="Line", startBeats=0, lengthBeats=8)
        s.need("add_notes", track=keys, clip="Line", notes=[{"note": 69, "start": 0, "length": 4, "velocity": 0.8}])
        flat = render(3.0)
        lanes(keys, "Line", lanes={"cc.11": [[0, 127, 5], [2, 64, 5]]})
        heard = render(3.0)
        falls = [heard.level(a, b) - flat.level(a, b) for a, b in ((0.2, 0.9), (1.2, 1.9))]
        check(abs(falls[0]) < 0.1 and abs(falls[1] + 11.9) < 0.3, f"CC 11 is the instrument's level ({falls[0]:.1f}, {falls[1]:.1f} dB)")
        lanes(keys, "Line", lanes={"cc.11": [], "pitchbend": [[0, 0, 5], [2, 1, 5]]})
        heard = render(3.0)
        ratio = heard.hertz(1.2, 1.9) / max(1.0, heard.hertz(0.2, 0.9))
        semitones = 12 * math.log2(max(1e-6, ratio))
        check(abs(semitones - 2.0) < 0.05, f"a bend is its pitch ({semitones:.2f} semitones)")
        lanes(keys, "Line", lanes={"pitchbend": []})
        s.need("clear_notes", track=keys, clip="Line")
        s.need("add_notes", track=keys, clip="Line", notes=[{"note": 69, "start": 0, "length": 1, "velocity": 0.8}])
        bare = render(3.0)
        lanes(keys, "Line", lanes={"cc.64": [[0.5, 127], [4, 0]]})
        held = render(3.0)
        check(bare.level(0.8, 1.4) < -80 < -40 < held.level(0.8, 1.9) and held.level(2.3, 2.9) < -80,
              f"the pedal holds a note until it comes up ({bare.level(0.8, 1.4):.0f}, {held.level(0.8, 1.9):.0f}, {held.level(2.3, 2.9):.0f} dB)")

        # Its SFZ reads CC 11: what it says, once.
        (s.work / "reads.sfz").write_text("<region> sample=sine.wav pitch_keycenter=69 lokey=0 hikey=127 ampeg_release=0.01 amplitude_oncc11=100\n",
                                          encoding="utf-8")
        own = s.need("load_sampler", file=str(s.work / "reads.sfz"))["track"]
        s.need("sampler_status", track=own, wait=30)
        s.need("set_track", track=keys, muted=True)
        for clip in s.need("list_notes", track=own)["clips"]:
            s.need("remove_clip", track=own, clip=clip["name"])
        s.need("add_midi_clip", track=own, name="Own", startBeats=0, lengthBeats=8)
        s.need("add_notes", track=own, clip="Own", notes=[{"note": 69, "start": 0, "length": 4, "velocity": 0.8}])
        lanes(own, "Own", lanes={"cc.11": [[0, 127, 5], [2, 64, 5]]})
        heard = render(3.0)
        fall = heard.level(1.2, 1.9) - heard.level(0.2, 0.9)
        check(-7.5 < fall < -5.0, f"an SFZ that reads CC 11 does with it what it says, once ({fall:.1f} dB)")

        # ---- Recorded ----
        s.need("new_project")
        s.need("set_tempo", bpm=120)
        s.need("midi_inputs", device=KEYS, enabled=True)
        s.need("add_midi_track", name="Played", instrument="opale-instrument")
        s.need("add_midi_clip", track="Played", name="Take", startBeats=0, lengthBeats=4)
        s.need("list_parameters", track="Played")
        s.need("transport", position=0)
        s.need("record", mode="midi", action="start")
        s.until(lambda: s.need("status")["playing"])
        time.sleep(0.4)
        s.say(KEYS, "b0 40 7f", "90 3c 64")
        for value in range(0, 128, 2):
            s.say(KEYS, f"b0 01 {value:02x}")
            time.sleep(0.012)
        time.sleep(0.3)
        s.say(KEYS, "80 3c 40", "e0 00 60", "b0 40 00", "b0 00 05", "b0 65 00")
        time.sleep(0.2)
        s.say(KEYS, "e0 00 40")
        time.sleep(0.2)
        s.need("record", mode="midi", action="stop")
        s.need("transport", action="stop")
        took = lanes("Played", "Take")
        notes = s.need("list_notes", track="Played")["clips"][0]["notes"]
        check(set(took) == {"cc.1", "cc.64", "pitchbend"} and len(notes) == 1, f"a take keeps the wheel, the pedal, the bend and the note ({sorted(took)})")
        wheel = took.get("cc.1", [[0, 0]])
        check(2 <= len(wheel) <= 20 and wheel[0][1] == 0 and wheel[-1][1] >= 126 and all(a[1] <= b[1] + 1 for a, b in zip(wheel, wheel[1:])),
              f"the wheel's 64 values are {len(wheel)} points, rising to {wheel[-1][1]}")
        down = took.get("cc.64", [])
        check([point[1] for point in down] == [0, 127, 0] and down[0][0] == 0 and down[1][0] <= notes[0]["start"] + 0.05 and down[2][0] > wheel[-1][0],
              f"the pedal's down and up, in their place, up before ({down})")
        s.need("undo", scope="midi")
        check(not lanes("Played", "Take") and not s.need("list_notes", track="Played")["clips"][0]["notes"], "one step back takes the take away")
        s.need("redo", scope="midi")
        check(lanes("Played", "Take") == took, "and one forward gives it back")

        # Over a curve that was there.
        lanes("Played", "Take", lanes={"cc.1": [[0, 100], [16, 100]]})
        recording = s.request({"cmd": "record", "mode": "midi", "action": "start"})
        check(recording.get("ok", False), "a second take begins")
        s.until(lambda: s.need("status")["playing"])
        time.sleep(0.6)
        s.say(KEYS, "b0 01 14")
        time.sleep(0.3)
        s.say(KEYS, "b0 01 28")
        time.sleep(0.2)
        s.need("record", mode="midi", action="stop")
        s.need("transport", action="stop")
        after = lanes("Played", "Take").get("cc.1", [])
        check(bool(after) and any(point[1] == 20 for point in after) and any(point[1] == 40 for point in after), f"it holds what was played ({after})")

        # ---- A MIDI file ----
        s.need("new_project")
        s.need("set_tempo", bpm=120)
        s.need("add_midi_track", name="Score", instrument="opale-instrument")
        s.need("add_midi_clip", track="Score", name="Part", startBeats=0, lengthBeats=8)
        s.need("add_notes", track="Score", clip="Part", notes=[{"note": 60 + n, "start": n, "length": 0.9, "velocity": 0.7} for n in range(8)])
        written = {"cc.1": [[0, 10], [4, 110], [8, 30]], "cc.11": [[0, 60, 5], [3, 100, 5]], "cc.64": [[1, 127], [2.5, 0], [6, 127]],
                   "pitchbend": [[0, 0], [2, -1], [4, 0]], "pressure": [[0, 0], [8, 100]]}
        lanes("Score", "Part", lanes=written)
        file = s.work / "part.mid"
        s.need("export_midi", track="Score", clip="Part", file=str(file))
        data = file.read_bytes()
        check(data.count(b"\xb0\x40\x7f") == 1 or b"\x40\x7f" in data, "the file has the pedal")
        known = [track["name"] for track in s.need("status")["midiTracks"]]
        s.need("import_midi", file=str(file))
        new = next(track["name"] for track in s.need("status")["midiTracks"] if track["name"] not in known)
        clip = s.need("list_notes", track=new)["clips"][0]
        back = lanes(new, clip["name"])
        check(set(back) == set(written) and len(clip["notes"]) == 8, f"read again, all of them and the notes ({sorted(back)})")
        worst = {}
        for name, points in written.items():
            if name in back:
                scale = 1.0 if name == "pitchbend" else 127.0
                was = [[0, 0, 5], *([*point, 5] for point in points)] if name == "cc.64" else points
                worst[name] = max(abs(value_at(back[name], beat / 16 + 0.02) - value_at(was, beat / 16 + 0.02)) / scale for beat in range(4, 126))
        # (A pedal still down at the end comes up there.)
        check(bool(worst) and max(worst.values()) < 0.03, f"with their curves ({', '.join(f'{name} {value:.3f}' for name, value in worst.items())})")
        few = {name: len(points) for name, points in back.items()}
        check(max(few.values()) < 24, f"in few points ({few})")

        # ---- The project ----
        project = s.work / "controllers.cydaw"
        before = lanes("Score", "Part")
        s.need("save_project", path=str(project))
        s.need("open_project", path=str(project))
        check(lanes("Score", "Part") == before, "saved and opened again, they are as they were")
    except Exception as error:  # noqa: BLE001 - a test says what stopped it
        failures.append(str(error))
        print("FAIL", repr(error), flush=True)
    finally:
        s.quit()
    print(f"{len(failures)} failure(s)", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
