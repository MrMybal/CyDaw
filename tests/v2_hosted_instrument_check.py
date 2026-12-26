"""Play a native-note CLAP instrument and verify independent mixer returns.

The DAW is launched in its usual isolated silent-test session. A VST3
instrument can also be supplied for the same keyboard and clip checks.
"""
import argparse
import json
import os
import time
import wave
from pathlib import Path
from tempfile import TemporaryDirectory

import v2_routing_check as session


def command(cmd, **fields):
    return session.need({"cmd": cmd, **fields}, cmd)


# What the last levels were made of, said when one is not as expected: when
# each was asked, whether the song played and where, the tracks' levels.
trace = []


def levels(seconds):
    loudest, start = {}, time.monotonic()
    trace.clear()
    while time.monotonic() - start < seconds:
        asked = time.monotonic() - start
        status = command("status")
        found = {meter["name"]: round(meter["peakDb"], 1) for meter in status["meters"]}
        trace.append((round(asked, 2), round(time.monotonic() - start, 2), status.get("playing"), status.get("position"), found))
        for name, peak in found.items():
            loudest[name] = max(loudest.get(name, -120.0), peak)
        time.sleep(0.04)
    return loudest


def arrangement(folder):
    command("new_project")
    command("set_tempo", bpm=120)
    changes = [dict(beat=4, bpm=60, numerator=7, denominator=8)]
    point = command("tempo_map", points=changes, beat=7.5)
    assert point == dict(beat=7.5, seconds=5.5, bar=3, numerator=7, denominator=8, bpm=60), point
    point = command("tempo_map", beat=4, anchorSeconds=2.4)
    assert abs(point["seconds"] - 2.4) < 1e-7, point
    assert abs(command("tempo_map", seconds=3.4)["beat"] - 5) < 1e-7
    source = folder / "tone.wav"
    session.write_wav(source, channels=2, seconds=1.5)
    command("add_audio_track", file=str(source))
    original_bytes = source.read_bytes()
    command("add_midi_track", name="Arrange synth", instrument="ambre-instrument")
    command("add_notes", track="Arrange synth", notes=[dict(note=60, start=0.5, length=1, velocity=0.8)])
    stems = folder / "stems"
    stems.mkdir()
    before = command("transport", action="rewind")
    refused = session.request({"cmd": "render_arrangement", "path": str(source), "from": 0.2, "to": 1.2})
    assert not refused["ok"] and source.read_bytes() == original_bytes, refused
    command("render_arrangement", path=str(stems), stems=True, **{"from": 0.2, "to": 1.2})
    after = command("transport")
    assert before == after, (before, after)
    files = sorted(stems.glob("*.wav"))
    assert len(files) >= 2, files
    for prefix in ("tone", "Arrange synth"):
        path = next(path for path in files if path.stem.endswith(prefix))
        with wave.open(str(path), "rb") as wav:
            assert (wav.getframerate(), wav.getnframes(), wav.getsampwidth()) == (48000, 48000, 3)
            assert any(wav.readframes(48000)), path
    frozen = command("freeze_midi", track="Arrange synth", tail=0.2)
    frozen_name = next(track["name"] for track in frozen["audioTracks"] if "Arrange synth - Freeze" in track["name"])
    command("transport", action="play", position=0)
    frozen_levels = levels(0.65)
    command("transport", action="stop")
    assert frozen_levels["Arrange synth"] <= -100 and frozen_levels[frozen_name] > -40, frozen_levels
    command("return_to_midi", track=frozen_name)

    # In the background: stopping the song leaves the freeze alone, a change
    # made meanwhile keeps the track in MIDI.
    def frozen_tracks():
        return [track["name"] for track in command("status")["audioTracks"] if "Arrange synth - Freeze" in track["name"]]

    def freeze_ends(before, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            made = [name for name in frozen_tracks() if name not in before]
            if made:
                return made
            time.sleep(0.05)
        return []

    before = frozen_tracks()
    asked = time.monotonic()
    command("freeze_midi", track="Arrange synth", tail=60, background=True)
    command("transport", action="play", position=0)
    command("transport", action="stop")
    assert not command("transport")["playing"]
    written = freeze_ends(before, 60)
    took = time.monotonic() - asked
    assert len(written) == 1, (before, written)
    command("return_to_midi", track=written[0])
    before = frozen_tracks()
    command("freeze_midi", track="Arrange synth", tail=60, background=True)
    command("add_notes", track="Arrange synth", notes=[dict(note=67, start=1.5, length=0.5, velocity=0.8)])
    assert freeze_ends(before, 3 * took + 2) == [], "a track changed while it was frozen stays MIDI"
    command("transport", action="play", position=0)
    assert levels(0.6)["Arrange synth"] > -40
    command("transport", action="stop")
    copied = folder / "collected"
    copied.mkdir()
    command("collect_media", path=str(copied))
    assert list(copied.glob("*.cydaw"))
    assert any(p.read_bytes() == source.read_bytes() for p in copied.rglob("*.wav"))
    command("new_project")
    original = source.with_name("original-moved.wav")
    source.rename(original)
    command("open_project", path=str(next(copied.glob("*.cydaw"))))
    deadline = time.monotonic() + 15
    while command("status").get("opening"):
        assert time.monotonic() < deadline
        time.sleep(0.05)
    point = command("tempo_map", beat=7.5)
    assert abs(point["seconds"] - 5.9) < 1e-7 and point["numerator"] == 7, point
    command("transport", action="play", position=0)
    assert levels(0.5)["tone"] > -24
    command("transport", action="stop")
    print("tempo map, aligned 48 000-frame stems, reversible freeze, and collected project reopened", flush=True)


def scenario(plugin, project, multiple):
    name = "External keys"
    command("new_project")
    command("add_midi_track", name=name)
    loaded = command("add_plugin", track=name, file=str(plugin.resolve()))
    assert loaded["ports"][0]["main"], loaded
    if multiple:
        assert len(loaded["ports"]) == 2, loaded
        command("instrument_returns", track=name)
        outputs = command("routing", track=name)["outputs"]
        returned = next(route["destination"] for route in outputs if route.get("instrumentBus") == 2)
        command("instrument_returns", track=name)
        assert command("routing", track=name)["outputs"] == outputs
    else:
        returned = None

    assert command("status")["speakersSilenced"]
    command("play_midi_note", note=60, on=True)
    loud = levels(0.45)
    command("play_midi_note", note=60, on=False)
    assert loud[name] > -40, loud
    if returned:
        assert 10 < loud[name] - loud[returned] < 14, loud
    print(f"{plugin.suffix} keyboard levels {loud}", flush=True)

    command("add_notes", track=name, notes=[dict(note=62, start=0.25, length=3.75, velocity=0.9)])
    command("transport", action="play", position=0)
    before = levels(0.4)
    command("transport", action="stop")
    assert before[name] > -40, (before, trace)
    command("save_project", path=str(project))
    command("new_project")
    opened = command("open_project", path=str(project))
    deadline = time.monotonic() + 15
    while command("status").get("opening"):
        assert time.monotonic() < deadline
        time.sleep(0.05)
    reopened = command("instrument_ports", track=name)
    assert reopened.get("ports") == loaded["ports"], (reopened, opened.get("warnings"))
    command("transport", action="play", position=0)
    loud = levels(0.7)
    command("transport", action="stop")
    assert loud[name] > -40, loud
    if returned:
        assert 10 < loud[name] - loud[returned] < 14, loud
        command("set_track", track=returned, gainDb=-12)
        time.sleep(0.4)
        command("transport", action="play", position=0)
        lower = levels(0.6)
        command("transport", action="stop")
        assert 22 < lower[name] - lower[returned] < 26, (lower, trace)
        print(f"{plugin.suffix} auxiliary fader -12 dB {lower}", flush=True)
        stems = project.parent / "plugin-stems"
        stems.mkdir()
        command("render_arrangement", path=str(stems), stems=True, **{"from": 0, "to": 0.8})
        for track in (name, returned.rsplit(" ", 1)[-1]):
            path = next(p for p in stems.glob("*.wav") if p.stem.endswith(track))
            with wave.open(str(path), "rb") as wav:
                assert wav.getnframes() == 38400 and any(wav.readframes(38400)), path
    print(f"{plugin.suffix} clip levels after reopening {loud}", flush=True)


def controlled(plugin, folder):
    # The wheel drawn in a clip reaches the plug-in; one it does not take
    # (a VST3's CC 7) stops nothing.
    name = "Wheel"
    command("new_project")
    command("set_tempo", bpm=120)
    command("add_midi_track", name=name)
    command("add_plugin", track=name, file=str(plugin.resolve()))
    command("add_notes", track=name, notes=[dict(note=62, start=0, length=4, velocity=0.9)])
    command("clip_lanes", track=name, lanes={"cc.1": [[0, 127, 5], [2, 32, 5]], "cc.7": [[0, 100], [4, 20]]})
    path = folder / f"wheel{plugin.suffix}.wav"
    command("render_arrangement", path=str(path), **{"from": 0, "to": 1.9})
    with wave.open(str(path), "rb") as wav:
        size = wav.getnchannels() * wav.getsampwidth()
        data = wav.readframes(wav.getnframes())
    left = [abs(int.from_bytes(data[at:at + wav.getsampwidth()], "little", signed=True)) for at in range(0, len(data), size)]
    before, after = max(left[int(0.3 * 48000):int(0.9 * 48000)]), max(left[int(1.2 * 48000):int(1.8 * 48000)])
    assert before > 0 and abs(after / before - 32 / 127) < 0.02, (before, after)
    print(f"{plugin.suffix} follows a clip's modulation wheel ({after / before:.3f} of its level at 32)", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--clap", required=True, type=Path)
    parser.add_argument("--vst3", type=Path)
    parser.add_argument("--arrangement", action="store_true")
    parser.add_argument("--port", type=int, default=47947)
    args = parser.parse_args()
    session.port = session.free_port(args.port)
    with TemporaryDirectory(prefix="cydaw-hosted-instrument-") as temp:
        folder = Path(temp)
        locations = folder / "locations.json"
        locations.write_text(json.dumps(dict(format="CyDAW Locations", version=1, folders={
            key: str(folder / key) for key in ("cache", "devices", "pluginExports", "presets", "mixes", "foundry", "banks")
        })), encoding="utf-8")
        os.environ.update(APPDATA=str(folder / "Roaming"), LOCALAPPDATA=str(folder / "Local"),
                          CYDAW_CONTROL_TOKEN="", CYDAW_LOCATIONS_FILE=str(locations),
                          CYDAW_DJ_COLLECTION_FILE=str(folder / "dj.json"))
        process = session.launch(args.exe, folder / "virtual-io.json")
        try:
            scenario(args.clap, folder / "clap.cydaw", True)
            controlled(args.clap, folder)
            if args.vst3:
                scenario(args.vst3, folder / "vst3.cydaw", False)
                controlled(args.vst3, folder)
            if args.arrangement:
                arrangement(folder)
        finally:
            session.close(process)


if __name__ == "__main__":
    main()
