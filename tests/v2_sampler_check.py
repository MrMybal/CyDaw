"""The sampler plays wherever its card goes, silently (master at -60 dB).

    python tests/v2_sampler_check.py --exe "<CyDAW 2.exe>" [--port 47826] [--host ... --plugin ...]

CyDAW 2 is started with its control port. Four stereo test notes (A3 and A4,
a soft and a loud layer each, the right channel at half the left) are
written, then:

* made into a sampler by their names (new_sampler): roots, layers, stereo;
* played through the track (its meter), and as an exported plug-in plays
  them (instrument_export_check, and the compiled runtime plug-in hosted
  offline when --host and --plugin are given);
* taken through a device (Ctrl+G), undo and redo, the project saved and
  opened, the workshop (a knob turned), My devices;
* read from an SFZ;
* the factory instruments, when the factory content is there: listed, one
  harpsichord and the looped violin played, also by the compiled plug-in.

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
port = 47826
host: str | None = None
plugin: str | None = None

SINE_RMS = 1 / math.sqrt(2)


def velocity_gain(velocity: float, range_db: float = 24.0) -> float:
    return 10 ** (range_db * (velocity - 1.0) / 20.0)


def write_note(path: Path, frequency: float, level: float, seconds: float = 2.0, rate: int = 44_100) -> None:
    frames = int(seconds * rate)
    data = bytearray()
    for index in range(frames):
        value = level * math.sin(2 * math.pi * frequency * index / rate)
        data += struct.pack("<hh", int(round(value * 32767)), int(round(0.5 * value * 32767)))
    with wave.open(str(path), "wb") as out:
        out.setnchannels(2)
        out.setsampwidth(2)
        out.setframerate(rate)
        out.writeframes(bytes(data))


def request(command: dict) -> dict:
    return exchange(port, command, 180)


def need(command: dict, what: str) -> dict:
    answer = request(command)
    if not answer.get("ok"):
        raise RuntimeError(f"{what}: {answer.get('error')}")
    return answer.get("result", {})


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def exported(track: str, what: str, note: int = 69, velocity: float = 0.9, expected: float | None = None,
             seconds: float = 0.6) -> dict:
    """The track's instrument as an exported plug-in plays it, offline."""
    result = need({"cmd": "instrument_export_check", "track": track, "note": note, "velocity": velocity,
                   "seconds": seconds}, "export " + what)
    playing = result.get("sampler") and result.get("waveform") == 7 and result.get("samplesReady")
    rms = result.get("rms", 0.0)
    close = abs(rms - expected) < expected * 0.12 if expected is not None else rms > 0.005
    check(bool(playing and close),
          f"{what}: the exported plug-in plays the samples (sampler {result.get('sampler')}, waveform "
          f"{result.get('waveform')}, ready {result.get('samplesReady')}, rms {rms:.4f}"
          + (f" for {expected:.4f})" if expected is not None else ")"))
    return result


def hosted(track: str, what: str, scratch: Path, expected: float | None, note: int = 69) -> None:
    """The compiled runtime plug-in, its state restored as a host does, a note played (velocity 0.8)."""
    if not host or not plugin:
        return
    state = scratch / "runtime-state.json"
    need({"cmd": "instrument_export_check", "track": track, "seconds": 0.1,
          "stateOut": str(state).replace(os.sep, "/")}, "state " + what)
    run = subprocess.run([host, plugin, str(state), str(note)], capture_output=True, text=True, timeout=180)
    lines = [line for line in run.stdout.splitlines() if line.strip().startswith("{")]
    result = json.loads(lines[-1]) if lines else {"error": run.stdout + run.stderr}
    rms = result.get("rms", 0.0)
    close = abs(rms - expected) < expected * 0.15 if expected is not None else rms > 0.005
    check(result.get("loaded") is True and close,
          f"{what}: the compiled plug-in, its state restored, plays the samples (rms {rms:.4f}"
          + (f" for {expected:.4f}" if expected is not None else "") + f"; {result.get('error', 'ok')})")


def heard(track: str, what: str) -> None:
    """The track plays its note (the master at -60 dB)."""
    need({"cmd": "set_master_gain", "gainDb": -60, "muted": True}, "master")
    need({"cmd": "transport", "action": "play", "position": 0}, "play")
    time.sleep(0.4)
    peak = -120.0
    end = time.time() + 1.0
    while time.time() < end:
        status = need({"cmd": "status"}, "status")
        for meter in status["meters"]:
            if meter["name"] == track:
                peak = max(peak, meter["peakDb"])
        if status["masterMeter"]["peakDb"] > -40:
            check(False, "the master stays quiet")
        time.sleep(0.05)
    need({"cmd": "transport", "action": "stop"}, "stop")
    time.sleep(0.3)
    check(peak > -24.0, f"{what}: the track plays it (peak {peak:.1f} dB)")


def nodes(track: str) -> list[dict]:
    return need({"cmd": "get_track_graph", "track": track}, "graph")["nodes"]


def plan_value(definition: str, key: str) -> float | None:
    """A value the generated sources set ("p.samplerValues[3]=12.000000000000f;")."""
    at = definition.find(key + "=")
    if at < 0:
        return None
    start = at + len(key) + 1
    return float(definition[start:definition.index("f;", start)])


def read_voice(path: Path) -> dict:
    """What an exported plug-in's voice data (.cyvoice) holds: the sampler's
    samples and zones, the sound model's zones."""
    data = path.read_bytes()
    at = 0

    def take(fmt: str):
        nonlocal at
        values = struct.unpack_from("<" + fmt, data, at)
        at += struct.calcsize("<" + fmt)
        return values if len(values) > 1 else values[0]

    def text() -> str:
        nonlocal at
        size = take("I")
        at += size
        return data[at - size:at].decode("utf-8")

    magic, version, parts = take("III")
    voice = {"magic": magic == 0x41565943, "version": version}
    if parts & 1:
        voice["sampler"] = text()
        samples = []
        for _ in range(take("I")):
            name = text()
            channels, frames, rate, _scale, _loop_start, _loop_end, count = take("iqdfqqQ")
            at += 2 * count
            samples.append({"name": name, "channels": channels, "frames": frames, "rate": rate, "pcm": count})
        voice["samples"] = samples
        voice["zones"] = take("I")
    elif parts & 2:
        voice["model"] = text()
        voice["modelZones"] = take("I")
    return voice


def scenario(scratch: Path) -> None:
    need({"cmd": "set_master_gain", "gainDb": -60, "muted": True}, "master")
    need({"cmd": "new_project"}, "new")
    notes = scratch / "notes"
    notes.mkdir()
    files = []
    for name, frequency, level in (("Test_A3_v1", 220.0, 0.2), ("Test_A3_v2", 220.0, 0.5),
                                   ("Test_A4_v1", 440.0, 0.2), ("Test_A4_v2", 440.0, 0.5)):
        path = notes / f"{name}.wav"
        write_note(path, frequency, level)
        files.append(str(path).replace(os.sep, "/"))

    # The simple sampler: one sound over the whole keyboard around its note;
    # another dropped replaces it.
    simple = need({"cmd": "add_midi_track", "name": "Simple", "instrument": "simple-sampler-instrument"}, "simple sampler")["name"]
    need({"cmd": "load_sampler", "track": simple, "file": files[2]}, "simple sample")
    held = need({"cmd": "sampler_map", "track": simple}, "simple map")["map"]["zones"]
    check(len(held) == 1 and held[0]["keys"] == [0, 127] and held[0]["root"] == 69,
          f"the simple sampler spreads its one sound over the keys ({held})")
    need({"cmd": "load_sampler", "track": simple, "file": files[0]}, "simple sample replaced")
    held = need({"cmd": "sampler_map", "track": simple}, "simple map")["map"]["zones"]
    check(len(held) == 1 and held[0]["root"] == 57 and "Test_A3_v1" in held[0]["file"], f"a sound dropped replaces it ({held})")
    refused = request({"cmd": "load_sampler", "track": simple, "file": files[0].replace(".wav", ".missing.wav")})
    check(not refused.get("ok"), "a sound that is not there is refused")
    need({"cmd": "remove_track", "track": simple}, "simple removed")

    made = need({"cmd": "new_sampler", "files": files}, "new sampler")
    track = made["track"]
    status = need({"cmd": "sampler_status", "track": track, "wait": 30}, "status")
    check(status.get("zones") == 4 and status.get("ready") == 4, f"four zones, decoded ({status})")
    zones = need({"cmd": "sampler_map", "track": track}, "map")["map"]["zones"]
    roots = sorted((zone["root"], tuple(zone["velocities"])) for zone in zones)
    check([root for root, _ in roots] == [57, 57, 69, 69] and roots[0][1][1] < roots[1][1][0],
          f"the names give the notes and the layers ({roots})")
    loud = 0.5 * velocity_gain(0.9) * SINE_RMS
    soft = 0.2 * velocity_gain(0.3) * SINE_RMS
    result = exported(track, "a top-level card", expected=loud)
    check(abs(result.get("rmsRight", 0) / max(result.get("rms", 1e-9), 1e-9) - 0.5) < 0.03,
          f"in stereo: the right at half the left ({result.get('rmsRight', 0):.4f})")
    exported(track, "a soft note", velocity=0.3, expected=soft)
    hosted(track, "a top-level card", scratch, 0.5 * velocity_gain(0.8) * SINE_RMS)
    need({"cmd": "add_midi_clip", "track": track, "start": 0, "length": 4}, "clip")
    need({"cmd": "add_notes", "track": track, "notes": [{"note": 69, "start": 0, "length": 3, "velocity": 0.9}]}, "notes")
    heard(track, "a top-level card")

    # Its voice section made into a device (notes in, sound out).
    section = [node["id"] for node in nodes(track)
               if node["type"] in ("voice-allocator", "sampler", "envelope", "gain", "voice-filter")]
    need({"cmd": "create_device", "track": track, "nodeIds": section, "name": "Sampler groupe"}, "group")
    check("sampler" not in [node["type"] for node in nodes(track)], "the card is inside a device now")
    exported(track, "inside a device", expected=loud)
    hosted(track, "inside a device", scratch, 0.5 * velocity_gain(0.8) * SINE_RMS)
    need({"cmd": "undo", "scope": "graph"}, "undo")
    check("sampler" in [node["type"] for node in nodes(track)], "undone, the card is back")
    exported(track, "undone", expected=loud)
    need({"cmd": "redo", "scope": "graph"}, "redo")
    exported(track, "redone", expected=loud)

    # Saved and opened.
    project = scratch / "sampler-check.cydaw"
    need({"cmd": "save_project", "path": str(project).replace(os.sep, "/")}, "save")
    need({"cmd": "new_project"}, "new")
    need({"cmd": "open_project", "path": str(project).replace(os.sep, "/")}, "open")
    exported(track, "reopened", expected=loud)
    heard(track, "reopened")

    # The device's inside in the workshop, a knob turned, written back.
    device = [node["id"] for node in nodes(track) if node["type"] not in
              ("midi-input", "voice-allocator", "envelope", "gain", "voice-filter", "master")][0]
    need({"cmd": "workshop", "action": "open_track", "track": track, "nodeId": device}, "workshop open")
    inside = need({"cmd": "get_track_graph", "track": "workshop"}, "workshop graph")["nodes"]
    cards = [node for node in inside if node["type"] == "sampler"]
    check(len(cards) == 1, "the workshop shows the card inside the device")
    if cards:
        need({"cmd": "set_node_parameter", "track": "workshop", "nodeId": cards[0]["id"],
              "parameter": "sampler.velocityDb", "value": 12.0}, "velocity range")
    need({"cmd": "workshop", "action": "close"}, "workshop close")
    result = exported(track, "after the workshop", expected=0.5 * velocity_gain(0.9, 12.0) * SINE_RMS)
    values = result.get("samplerValues", [])
    check(len(values) > 3 and abs(values[3] - 12.0) < 1e-3, f"the knob turned in the workshop reached the plug-in ({values[:4]})")

    # In My devices, then on another track.
    need({"cmd": "workshop", "action": "open_track", "track": track, "nodeId": 0}, "workshop instrument")
    need({"cmd": "workshop", "action": "info", "name": "Sampler check"}, "name")
    saved = need({"cmd": "workshop", "action": "save", "asNew": True}, "library save")
    written = Path(saved.get("written", ""))
    try:
        need({"cmd": "workshop", "action": "close"}, "workshop close")
        other = need({"cmd": "add_midi_track", "name": "Autre"}, "track")
        other_name = other.get("name", "Autre")
        need({"cmd": "insert_my_device", "track": other_name, "name": written.stem}, "library insert")
        exported(other_name, "from My devices", expected=0.5 * velocity_gain(0.9, 12.0) * SINE_RMS)
    finally:
        if written.is_file():
            written.unlink()

    # An SFZ: the same notes, A4 only, its loud layer louder by 6 dB.
    sfz = notes / "test.sfz"
    sfz.write_text("// test\n<group> lokey=c3 hikey=c6\n"
                   "<region> sample=Test_A4_v1.wav pitch_keycenter=a4 lovel=1 hivel=63\n"
                   "<region> sample=Test_A4_v2.wav pitch_keycenter=a4 lovel=64 hivel=127 volume=-6\n",
                   encoding="utf-8")
    loaded = need({"cmd": "load_sampler", "file": str(sfz).replace(os.sep, "/")}, "sfz")
    need({"cmd": "sampler_status", "track": loaded["track"], "wait": 30}, "sfz status")
    exported(loaded["track"], "an SFZ", note=69, velocity=0.9, expected=loud * 10 ** (-6 / 20))

    # Exported as a native project (generated only, not built): the plan in
    # its sources, the zones and every sample whole in its voice data.
    need({"cmd": "workshop", "action": "open_track", "track": track, "nodeId": 0}, "workshop instrument")
    folder = scratch / "export"
    answer = need({"cmd": "workshop", "action": "vst3_export", "folder": str(folder).replace(os.sep, "/")}, "vst3 project")
    project = Path(answer["project"])
    definition = (project / "generated" / "Definition.cpp").read_text(encoding="utf-8")
    velocity_range = plan_value(definition, "p.samplerValues[3]")
    check("PolyOscillatorWaveform>(7)" in definition and definition.count("p.samplerValues[") >= 10
          and velocity_range is not None and abs(velocity_range - 12.0) < 1e-6,
          f"the plug-in's plan says sampler, with the knob turned in the workshop ({velocity_range})")
    check('d.voiceAssets="Voice.cyvoice"' in definition
          and "CYDAW_VOICE_ASSETS" in (project / "CMakeLists.txt").read_text(encoding="utf-8"),
          "the plug-in looks for its voice data, and its build puts it in the bundle")
    voice_file = project / "generated" / "Voice.cyvoice"
    voice = read_voice(voice_file) if voice_file.is_file() else {}
    samples = voice.get("samples", [])
    check(voice.get("magic") and voice.get("zones") == 4 and len(samples) == 4
          and all(s["channels"] == 2 and s["frames"] == 88_200 and s["pcm"] == 2 * 88_200 for s in samples)
          and sorted(s["name"] for s in samples) == sorted(f"{n}.wav" for n in ("Test_A3_v1", "Test_A3_v2", "Test_A4_v1", "Test_A4_v2")),
          f"the voice data carries the zones and every sample whole, by file name (inside its device; {voice.get('zones')} zones, "
          f"{[(s['name'], s['frames']) for s in samples]})")
    need({"cmd": "workshop", "action": "close"}, "workshop close")

    # The factory instruments, when built.
    listed = need({"cmd": "factory_instruments"}, "factory")
    instruments = {item["key"]: item for item in listed.get("instruments", [])}
    if not instruments:
        print("skip the factory instruments: none in", listed.get("folder"), flush=True)
        return
    check(len(instruments) >= 17, f"the factory instruments are listed ({len(instruments)})")
    # Bank registries can be absent in a clean profile. Inspect the actual map
    # paths before optional factory checks; synthetic decoding above never skips.
    bank_root = Path(need({"cmd": "banks", "action": "list"}, "bank paths")["folder"])
    def missing_samples(key):
        mapping = json.loads(Path(instruments[key]["map"]).read_text(encoding="utf-8-sig"))
        missing = 0
        for zone in mapping.get("zones", []):
            name = zone.get("file", "")
            path = (bank_root / name[5:] if name.startswith("bank:") else
                    Path(listed["folder"]) / name[8:] if name.startswith("factory:") else Path(name))
            missing += not path.is_file()
        return missing

    for key, note, seconds in (("harpsichord-italian", 60, 0.8), ("violin-arco", 67, 20.0)):
        if key not in instruments:
            check(False, f"{key} is a factory instrument")
            continue
        if (missing := missing_samples(key)) > 0 and os.environ.get("CYDAW_REQUIRE_FACTORY_SAMPLES") != "1":
            print(f"skip optional factory bank {key}: {missing} samples are not installed", flush=True)
            continue
        added = need({"cmd": "add_factory_instrument", "key": key}, key)
        status = need({"cmd": "sampler_status", "track": added["track"], "wait": 60}, key + " status")
        check(status.get("ready") == status.get("zones") and status.get("failed") == 0,
              f"{key}: every sample found and decoded ({status.get('ready')}/{status.get('zones')})")
        result = exported(added["track"], key, note=note, velocity=0.8, seconds=seconds)
        if key == "violin-arco":
            check(result.get("tailRms", 0) > result.get("rms", 1) * 0.25,
                  f"the violin's loop holds the note past its recording ({result.get('tailRms', 0):.4f} at 20 s)")
        hosted(added["track"], key, scratch, None, note)

    # The pianos made from others' notes: a honky-tonk (each note twice, detuned), a felt piano.
    for key in ("upright-honky-tonk", "felt-piano"):
        if key not in instruments:
            check(False, f"{key} is a factory instrument")
            continue
        if (missing := missing_samples(key)) > 0 and os.environ.get("CYDAW_REQUIRE_FACTORY_SAMPLES") != "1":
            print(f"skip optional factory bank {key}: {missing} samples are not installed", flush=True)
            continue
        added = need({"cmd": "add_factory_instrument", "key": key}, key)
        status = need({"cmd": "sampler_status", "track": added["track"], "wait": 60}, key + " status")
        check(status.get("ready") == status.get("zones") and status.get("failed") == 0,
              f"{key}: its notes found (those of the piano it comes from, {status.get('ready')}/{status.get('zones')})")
        exported(added["track"], key, note=60, velocity=0.6)

    # The same instruments as sound models (the companion's analysis of the notes),
    # when the factory models are here (they are not in the repository yet).
    models = Path(__file__).resolve().parents[1] / "content" / "factory" / "Sound Models"
    for key in ("harpsichord-italian", "grand-steinway"):
        if not instruments.get(key, {}).get("model"):
            if not models.is_dir():
                print(f"skip {key} as a sound model: no factory models here", flush=True)
                continue
            check(False, f"{key} has a sound model")
            continue
        added = need({"cmd": "add_factory_instrument", "key": key, "model": True}, key + " model")
        result = need({"cmd": "instrument_export_check", "track": added["track"], "note": 60, "velocity": 0.8,
                       "seconds": 1.0}, key + " model export")
        check(result.get("soundModel") and result.get("waveform") == 6 and result.get("rms", 0) > 0.003,
              f"{key}: its sound model plays, also as an exported plug-in (rms {result.get('rms', 0):.4f}, "
              f"{result.get('description', '')})")


def main() -> int:
    global port, host, plugin
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=47826)
    parser.add_argument("--host", help="cydaw_graph_runtime_host, to play the compiled runtime plug-in")
    parser.add_argument("--plugin", help="CyDAW Graph Runtime.vst3")
    arguments = parser.parse_args()
    port = free_port(arguments.port)
    host = str(Path(arguments.host).resolve()) if arguments.host else None
    plugin = str(Path(arguments.plugin).resolve()) if arguments.plugin else None
    scratch = Path(tempfile.mkdtemp(prefix="cydaw-sampler-"))
    # The banks where the person keeps them; the devices, a folder of its own.
    folders = {}
    try:
        kept = Path(os.environ.get("CYDAW_LOCATIONS_FILE") or Path(os.environ["APPDATA"]) / "CyDAW" / "Locations.json")
        folders = json.loads(kept.read_text(encoding="utf-8")).get("folders", {})
    except (KeyError, OSError, ValueError):
        pass
    locations = scratch / "Locations.json"
    locations.write_text(json.dumps({"format": "CyDAW Locations", "version": 2,
                                     "folders": {**folders, "devices": str(scratch / "Devices")}}), encoding="utf-8")
    environment = dict(os.environ, CYDAW_NO_RECOVERY="1", CYDAW_LOCATIONS_FILE=str(locations))
    executable = str(Path(arguments.exe).resolve())
    process = subprocess.Popen([executable, f"--control-port={port}", "--silent", "--window-size=1500x900"],
                               env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
    try:
        for _ in range(200):
            try:
                request({"cmd": "ping"})
                break
            except OSError:
                time.sleep(0.2)
        scenario(scratch)
    except Exception as error:  # noqa: BLE001 - reported as a failure
        failures.append(str(error))
        print("FAIL", error, flush=True)
    finally:
        try:
            request({"cmd": "quit"})
        except OSError:
            pass
        try:
            process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            process.kill()
        shutil.rmtree(scratch, ignore_errors=True)
    print("failures:", len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
