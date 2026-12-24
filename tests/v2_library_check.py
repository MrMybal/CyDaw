"""The library: one place, one search, the same gestures for every kind of thing. Silent and hidden.

    python tests/v2_library_check.py --exe "<CyDAW 2.exe>" [--port 47860]

Two small banks of the test's own (one here, one never downloaded), a folder of sounds, the presets and
instruments CyDAW ships. Then, through the remote command and the pointer's own clicks:

* the tree and its counts, a branch, the filters, "installed only", the search over everything;
* the favourites, the recent things, kept from one session to the next;
* everything heard before it is loaded, the project left as it was; nothing fetched by listening;
* a double click: an instrument takes the place of the track's, its effects kept; the other choices;
* the small list a "+" opens, reduced to what can go there; a drag from the docked library to a card;
* the preset list of a card: a click tries one, Escape puts the settings back;
* the docked library and the large window: one place, one selection;
* no frame held up while the presets are read.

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
import tempfile
import time
import wave
from pathlib import Path

from control_port import exchange, free_port

failures: list[str] = []
port = 47860
RATE = 44100


def request(command: dict, timeout: float = 60.0) -> dict:
    return exchange(port, command, timeout)


def need(command: dict, what: str = "") -> dict:
    answer = request(command)
    if not answer.get("ok"):
        raise RuntimeError(f"{what or command.get('cmd')}: {answer.get('error')}")
    return answer.get("result", {})


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def wait_for(condition, seconds: float = 30.0, step: float = 0.15) -> bool:
    deadline = time.time() + seconds
    while time.time() < deadline:
        if condition():
            return True
        time.sleep(step)
    return bool(condition())


def write_wav(path: Path, hz: float, seconds: float = 0.6) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = bytearray()
    for n in range(int(seconds * RATE)):
        data += struct.pack("<h", int(16000 * math.sin(2 * math.pi * hz * n / RATE) * math.exp(-n / RATE * 6)))
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes(bytes(data))


def library(**command) -> dict:
    command.setdefault("limit", 60)
    return need(dict(command, cmd="library_window"), "library_window")


def spots(prefix: str) -> list[dict]:
    # Forgotten first: what is no longer drawn would still be listed.
    need({"cmd": "ui_spots", "record": False})
    need({"cmd": "ui_spots", "record": True, "filter": prefix})
    time.sleep(0.25)
    found = need({"cmd": "ui_spots", "record": True, "filter": prefix}).get("spots", [])
    return [spot for spot in found if spot["key"].startswith(prefix)]


def spot(prefix: str, seconds: float = 4.0) -> dict | None:
    found: list[dict] = []
    wait_for(lambda: found.extend(spots(prefix)) or bool(found), seconds)
    return found[0] if found else None


def pointer(*events: dict) -> None:
    need({"cmd": "ui_input", "events": list(events)}, "input")


def click(at: dict, button: int = 0, twice: bool = False) -> None:
    once = [{"type": "down", "button": button}, {"type": "wait", "frames": 2}, {"type": "up", "button": button}, {"type": "wait", "frames": 1}]
    pointer({"type": "move", "x": at["x"], "y": at["y"]}, {"type": "wait", "frames": 2}, *once, *(once if twice else []), {"type": "wait", "frames": 3})


def key(name: str) -> None:
    pointer({"type": "key", "key": name}, {"type": "wait", "frames": 3})


def drag(start: dict, end: dict) -> None:
    moves = [{"type": "move", "x": start["x"] + (end["x"] - start["x"]) * step / 8, "y": start["y"] + (end["y"] - start["y"]) * step / 8}
             for step in range(1, 9)]
    pointer({"type": "move", "x": start["x"], "y": start["y"]}, {"type": "wait", "frames": 2}, {"type": "down"}, {"type": "wait", "frames": 2},
            *moves, {"type": "wait", "frames": 3}, {"type": "up"}, {"type": "wait", "frames": 4})


def tracks() -> list[dict]:
    status = need({"cmd": "status"}, "status")
    return status["midiTracks"] + status["audioTracks"]


def cards(track: str) -> list[str]:
    graph = need({"cmd": "get_track_graph", "track": track}, "graph")
    # What comes in and goes out of the track are cards of the graph too.
    return [node["type"] for node in graph["nodes"] if node["type"] not in ("midi-input", "audio-input", "master")]


def launch(exe: str, environment: dict) -> subprocess.Popen:
    process = subprocess.Popen([str(Path(exe).resolve()), f"--control-port={port}", "--silent", "--window-size=1500x900"],
                               env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(250):
        try:
            request({"cmd": "ping"})
            break
        except OSError:
            if process.poll() is not None:
                raise RuntimeError(f"CyDAW stopped ({process.returncode})") from None
            time.sleep(0.2)
    need({"cmd": "set_master_gain", "gainDb": -60, "muted": True}, "master muted")
    return process


def close(process: subprocess.Popen) -> None:
    try:
        request({"cmd": "quit"})
    except OSError:
        pass
    try:
        process.wait(timeout=30)
    except subprocess.TimeoutExpired:
        process.kill()


def places() -> None:
    opened = library(show=True, place="all", query="")
    check(wait_for(lambda: not library()["reading"], 40), "the library is read")
    check(wait_for(lambda: library(limit=1)["tree"].get("bank") == 2 and need({"cmd": "samples_status"})["samples"] == 5, 40), "the sounds and the banks too")
    tree = library(limit=1)["tree"]
    check(opened["shown"] and all(tree.get(kind, 0) > 20 for kind in ("instrument", "preset", "effect")),
          f"every kind has its count ({ {kind: tree.get(kind) for kind in ('instrument', 'preset', 'effect', 'model', 'project', 'bank')} })")
    everything = library(place="all", query="")
    check(everything["place"] == "all" and everything["rows"] == everything["total"],
          f"« everything » is all of it, sounds included ({everything['rows']} / {everything['total']})")

    # A branch, then what narrows it.
    basses = library(place="preset", branch="bass", limit=500)
    check(basses["rows"] == tree.get("preset/bass") and all(entry["branch"] == "bass" for entry in basses["entries"]),
          f"the bass presets: the tree's count and the list agree ({basses['rows']})")
    device = basses["entries"][0]["device"]
    one = library(devices=[device], limit=500)
    check(0 < one["rows"] < basses["rows"] and {entry["device"] for entry in one["entries"]} == {device}, f"one device's only ({device}: {one['rows']})")
    library(devices=[], origins=[])
    missing = [entry for entry in library(place="instrument", limit=500)["entries"] if entry["missing"]]
    check(bool(missing) and all(entry["state"] and entry["licence"] for entry in missing),
          f"what is not here says how much there is to fetch, and its licence ({len(missing)}, {missing[0]['state'] if missing else '-'})")
    here = library(installed=True, limit=500)
    check(here["rows"] > 0 and not any(entry["missing"] for entry in here["entries"]), f"installed only ({here['rows']})")
    library(installed=False)

    # One search over everything.
    found = library(place="all", query="reverb")
    kinds = {identifier.split(":")[0] for identifier in found["ids"]}
    check(found["rows"] < everything["rows"] and len(kinds) >= 2, f"one search over every kind ({found['rows']}: {sorted(kinds)})")
    nothing = library(query="zzqx nothing")
    check(nothing["rows"] == 0 and not nothing["selected"], "nothing found, nothing left chosen beside the list")
    library(query="")
    library(place="sound", query="bell")
    check(wait_for(lambda: library()["names"] == ["My Bell"], 10), f"the person's folder is searched the same way ({library()['names']})")
    library(query="")
    bank = library(place="bank")
    check(sorted(bank["names"]) == ["Far bank", "Near bank"], f"the banks are a place of the library ({bank['names']})")
    need({"cmd": "show_dialog", "name": "banks"}, "banks")
    time.sleep(0.3)
    check(library()["place"] == "bank" and library()["shown"], "the banks' menu opens the library there")
    # The banks counted again: an instrument whose sounds are away is never said to be here meanwhile.
    seen = set()
    for turn in range(3):
        need({"cmd": "show_dialog", "name": "banks"}, "banks")
        until = time.monotonic() + 2.5
        while time.monotonic() < until:
            seen.add(sum(entry["missing"] for entry in library(place="instrument", limit=500)["entries"]))
    check(seen == {len(missing)}, f"what is away stays so while the disk is read again ({sorted(seen)})")


def favourites() -> tuple[str, str]:
    preset = library(place="preset", branch="bass")["ids"][0]
    sound = library(place="sound")["ids"][0]
    library(place="preset", select=preset, favourite=True)
    library(place="sound", select=sound, favourite=True)
    library(place="favourites")
    check(wait_for(lambda: set(library()["ids"]) == {preset, sound}, 5), f"the favourites hold every kind ({library()['names']})")
    return preset, sound


def listening() -> None:
    before, dirty = tracks(), need({"cmd": "status"}, "status")["dirty"]
    rows = library(place="preset", branch="bass", limit=500)["entries"]
    ambre = next((entry for entry in rows if entry["device"] == "Ambre"), rows[0])

    def heard(what: str, **command) -> None:
        library(listen=True, **command)
        check(wait_for(lambda: library()["listening"] == "playing", 8), f"{what}: it plays")
        check(wait_for(lambda: library()["listenPeak"] > 0.005, 6), f"{what}: and it sounds (peak {library()['listenPeak']:.3f})")

    heard(f"an instrument's preset ({ambre['name']})", select=ambre["id"], phrase=0)
    effect = library(place="preset", branch="space")["entries"][0]
    heard(f"an effect's preset on a test sound ({effect['name']})", select=effect["id"], material=1)
    device = next(entry for entry in library(place="effect", branch="eq")["entries"] if entry["audible"])
    heard(f"an effect ({device['name']})", select=device["id"], material=2)
    library(listen=False)
    check(wait_for(lambda: library()["listening"] == "idle", 4), "stopped")
    check(tracks() == before and need({"cmd": "status"}, "status")["dirty"] == dirty, "listening leaves the project as it was")
    away = next(entry for entry in library(place="instrument", limit=500)["entries"] if entry["missing"])
    refused = library(select=away["id"], listen=True)
    check(refused["listening"] == "failed" and bool(refused["listenError"]), f"what is not here says why it is silent ({refused['listenError']})")
    check(not need({"cmd": "banks"}, "banks").get("busy"), "and nothing is fetched by listening")


def loading() -> None:
    need({"cmd": "new_project"}, "new project")
    had = len(tracks())
    library(place="preset", branch="bass", select=library(place="preset", branch="bass")["ids"][0])
    made = library(load=True)
    names = [track["name"] for track in tracks()]
    check(made["loaded"] and len(names) == max(1, had) and any("synth" in card for card in cards(names[0])),
          f"a preset brings its instrument ({names}: {cards(names[0])})")
    # An effect behind it, then another instrument: only the instrument changes.
    effect = library(place="effect", branch="space")["ids"][0]
    library(select=effect, load=True)
    before = cards(names[0])
    other = next(entry for entry in library(place="instrument", branch="synths")["entries"] if entry["name"] == "Opale")
    planned = library(select=other["id"])
    library(load=True)
    after = cards(tracks()[0]["name"])
    check(len(tracks()) == len(names) and before != after and "opale-synth" in after and before[-1] == after[-1],
          f"another instrument takes its place, the effect stays ({planned['action']}: {before} -> {after})")
    choices = planned["choices"]
    check(len(choices) >= 2, f"the other choices are named ({choices})")
    library(select=other["id"], load=1)
    check(len(tracks()) == len(names) + 1, "the second one: on a new track")
    recent = library(place="recent")
    check(recent["ids"][:1] == [other["id"]] and effect in recent["ids"], f"the recent things, the last first ({recent['names'][:4]})")
    sound = library(place="sound", select=library(place="sound")["ids"][0])
    library(load=True)
    check(len(tracks()) == len(names) + 2, f"a sound makes an audio track ({sound['action']})")


def one_card_instruments(scratch: Path) -> None:
    # Poly Bass is one card, with no voice section: it swaps with the others all the same.
    need({"cmd": "new_project"}, "new project")
    need({"cmd": "add_midi_track", "name": "Swap", "instrument": ""}, "track")
    library(show=True, place="instrument", branch="synths", query="")

    def put(identifier: str) -> None:
        kind = identifier.split(":")[0]
        library(place=kind, branch="", select=identifier)
        check(library(load=True)["loaded"], f"{identifier}: loaded")

    def wires() -> set:
        graph = need({"cmd": "get_track_graph", "track": "Swap"}, "graph")
        types = {node["id"]: node["type"] for node in graph["nodes"]}
        return {(types[wire["source"]], types[wire["destination"]]) for wire in graph["connections"]}

    def loudest() -> float:
        need({"cmd": "set_master_gain", "gainDb": 0.0, "muted": False}, "master for the export")
        path = scratch / "swap.wav"
        path.unlink(missing_ok=True)
        need({"cmd": "export_mix", "path": str(path)}, "export")
        wait_for(lambda: not need({"cmd": "status"}, "status").get("exporting"), 60)
        need({"cmd": "set_master_gain", "gainDb": -60, "muted": True}, "master")
        # Read by hand: the export's header is the extensible one, which wave.py only knows since Python 3.12.
        file = path.read_bytes()
        at, width, data = 12, 0, b""
        while at + 8 <= len(file):
            chunk, size = file[at:at + 4], struct.unpack("<I", file[at + 4:at + 8])[0]
            if chunk == b"fmt ":
                width = struct.unpack("<H", file[at + 22:at + 24])[0] // 8
            elif chunk == b"data":
                data = file[at + 8:at + 8 + size]
            at += 8 + size + size % 2
        if width == 4:
            return max((abs(value) for (value,) in struct.iter_unpack("<f", data)), default=0.0)
        whole = range(0, len(data) - width + 1, width)
        return max((abs(int.from_bytes(data[at:at + width], "little", signed=True)) for at in whole), default=0) / float(1 << (8 * width - 1))

    tracks_before = len(tracks())
    put("instrument:opale-synth")
    put("effect:arpege")
    put("effect:dark-room")
    need({"cmd": "add_midi_clip", "track": "Swap", "name": "notes", "startBeats": 0, "lengthBeats": 4}, "clip")
    need({"cmd": "add_notes", "track": "Swap", "clip": "notes", "notes": [{"note": 48, "start": 0, "length": 2, "velocity": 1.0}]}, "notes")
    put("instrument:poly-bass")
    kept = {("arpege", "poly-bass"), ("poly-bass", "dark-room"), ("dark-room", "master")}
    check(kept <= wires() and "opale-synth" not in cards("Swap") and len(tracks()) == tracks_before,
          f"an instrument in one card takes another's place, its MIDI effect and its effect kept ({sorted(wires())})")
    heard = loudest()
    check(heard > 0.01, f"and it is heard ({heard:.3f})")
    basses = library(place="preset", branch="bass", limit=500)["entries"]
    preset = next((entry for entry in basses if entry["device"] == "Poly Bass"), None)
    if preset is not None:
        put("instrument:ambre-synth")
        check({("arpege", "voice-allocator"), ("dark-room", "master")} <= wires() and "poly-bass" not in cards("Swap")
              and any(end == "dark-room" for _, end in wires()), f"and the other way round ({sorted(wires())})")
        put(preset["id"])
        check(kept <= wires() and len(tracks()) == tracks_before, f"its preset too, on the same track ({preset['name']}: {cards('Swap')})")


def small_lists() -> None:
    # A new project keeps the library: what is dropped from it still lands.
    need({"cmd": "new_project"}, "new project")
    total = library(place="all", query="")["total"]
    library(show=False)
    need({"cmd": "add_midi_track", "name": "Mine", "instrument": ""}, "track")
    library(pick="device")
    check(wait_for(lambda: library()["picker"]["open"], 5), "a « + » opens the small list")
    offered = library()["picker"]
    check("Dark Room" not in offered["names"] and "Arpeggiator" in offered["names"],
          "an empty instrument track: no audio effect offered before its instrument")
    check(0 < offered["rows"] < total and "Near bank" not in offered["names"], f"with what can go there ({offered['title']}, {offered['rows']} things)")
    field = spot("library-pick:search")
    check(field is not None, "its search is shown")
    pointer({"type": "text", "text": "opale"}, {"type": "wait", "frames": 4})
    narrowed = library()["picker"]
    check(narrowed["rows"] < offered["rows"] and "Opale" in narrowed["names"], f"typed at once: narrowed ({narrowed['rows']}: {narrowed['names'][:3]})")
    row = spot("library-pick:instrument:opale-synth")
    check(row is not None, "its row is there")
    if row is not None:
        click(row, twice=True)
    check(wait_for(lambda: "opale-synth" in cards("Mine"), 5), f"a double click puts it on the track ({cards('Mine')})")
    check(wait_for(lambda: not library()["picker"]["open"], 5), "and the list closes")

    # The docked library: a row dragged onto the track's devices.
    need({"cmd": "set_view", "view": 10}, "docked")
    effect = library(place="effect", branch="space")["ids"][0]
    before = cards("Mine")
    row, target = spot(f"library-row:{effect}"), spot("add-device")
    check(row is not None and target is not None, "the docked library shows the same place")
    if row is not None and target is not None:
        drag(row, target)
        check(wait_for(lambda: len(cards("Mine")) == len(before) + 1, 5), f"dragged behind the instrument ({cards('Mine')})")
    # Onto a track of the arrangement: an instrument takes its instrument's place, the effect stays.
    library(place="instrument", branch="synths")
    lane, instrument = spot("track-header:Mine"), spot("library-row:instrument:ambre-synth")
    check(lane is not None and instrument is not None, "the arrangement's tracks are there")
    if lane is not None and instrument is not None:
        had = len(tracks())
        lane = {"x": lane["x"] + 400, "y": lane["y"]} # its lane, right of its header
        drag(instrument, lane)
        check(wait_for(lambda: "ambre-synth" in cards("Mine") and "opale-synth" not in cards("Mine"), 5) and len(tracks()) == had
              and len(cards("Mine")) == len(before) + 1, f"dragged onto its lane: replaced ({cards('Mine')})")
        drag(spot("library-row:instrument:opale-synth"), {"x": lane["x"], "y": lane["y"] + 200})
        check(wait_for(lambda: len(tracks()) == had + 1, 5), f"dragged below the tracks: a new one ({[track['name'] for track in tracks()]})")
    library(place="effect", branch="space")
    click(spot(f"library-row:{effect}") or {"x": 0, "y": 0})
    check(library()["selected"] == effect, "a click chooses it")
    library(show=True)
    check(library()["selected"] == effect and library()["branch"] == "space", "the large window: the same place, the same choice")
    library(show=False)


def presets_of_a_card() -> None:
    track = tracks()[-1]["name"]

    def settings() -> list:
        graph = need({"cmd": "get_track_graph", "track": track}, "graph")
        return [node.get("parameters") for node in graph["nodes"]]

    button = next((found for found in spots("presets-open:") if "opale" in found["key"]), None)
    check(button is not None, "the card has its presets' button")
    if button is None:
        return
    before = settings()
    click(button)
    check(spot("presets:search") is not None, "its list opens, with a search")
    kinds = [found["key"] for found in spots("presets-kind:")]
    check(len(kinds) > 3, f"and its categories ({len(kinds)})")
    rows = spots("preset:")
    check(len(rows) > 3, f"and its presets ({len(rows)} in sight)")
    if len(rows) > 3:
        click(rows[2])
        tried = settings()
        check(tried != before, f"a click tries one on the track ({rows[2]['key']})")
        key("escape")
        check(settings() == before, "Escape puts the settings back")
        check(not spots("presets:search"), "and closes the list")


def layers() -> None:
    library(place="instrument", branch="samplers")
    made = library(select="instrument:instrument-layer", load=1)
    library(place="instrument", branch="synths")
    track = tracks()[-1]["name"] if made["loaded"] else ""

    def pads() -> list:
        return need({"cmd": "rack", "track": track}, "rack")["pads"]

    had = len(pads())
    check(had > 0, f"an Instrument Layer, from the library ({had} layers)")
    target = spot("add-layer")
    check(target is not None, "its « + Layer » is there")
    if target is None:
        return
    drag(spot("library-row:instrument:ambre-synth"), target)
    check(wait_for(lambda: len(pads()) == had + 1, 5), "an instrument dragged onto it: a layer more")
    library(place="instrument", branch="drums")
    drag(spot("library-row:instrument:drum-rack"), target)
    time.sleep(0.4)
    check(len(pads()) == had + 1, "a set of instruments is refused there, and leaves no layer behind")


def main() -> int:
    global port
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=port)
    args = parser.parse_args()
    port = free_port(args.port)
    scratch = Path(tempfile.mkdtemp(prefix="cydaw-library-"))
    process = None
    try:
        banks = scratch / "Banks"
        for index, name in enumerate(("Kick One", "Snare One", "Soft Pad", "Low Bass")):
            write_wav(banks / "near" / "Sounds" / f"{name}.wav", 80.0 * (index + 1))
        write_wav(scratch / "Mine" / "My Bell.wav", 880.0)
        registry = scratch / "registry"
        (registry / "BankLists").mkdir(parents=True)
        near = [[file.relative_to(banks / "near").as_posix(), file.stat().st_size] for file in sorted((banks / "near").rglob("*.wav"))]
        # Named as the bank some of the factory instruments play.
        far = [["Aerophones/Edge-blown Aerophones/Baroque Alto Recorder/Sustain/AltRecorder_Sus_F3_rr1_Main.wav", 5_000_000]]
        listed = []
        for bank, title, files in (("near", "Near bank", near), ("vcsl", "Far bank", far)):
            (registry / "BankLists" / f"{bank}.json").write_text(json.dumps({"files": files}), encoding="utf-8")
            listed.append({"id": bank, "title": title, "author": "CyDAW tests", "licence": "CC0-1.0", "baseUrl": "http://127.0.0.1:9/",
                           "list": f"BankLists/{bank}.json", "count": len(files), "bytes": sum(size for _, size in files)})
        (registry / "banks.json").write_text(json.dumps({"format": "cydaw-banks", "version": 1, "banks": listed}), encoding="utf-8")
        locations = scratch / "Locations.json"
        locations.write_text(json.dumps({"format": "CyDAW Locations", "version": 1, "folders": {
            name: str(scratch / name) for name in ("downloads", "cache", "aiModels", "presets", "devices", "soundModels")}
            | {"banks": str(banks)}}), encoding="utf-8")
        environment = dict(os.environ, APPDATA=str(scratch / "Roaming"), LOCALAPPDATA=str(scratch / "Local"), CYDAW_NO_RECOVERY="1",
                           CYDAW_LOCATIONS_FILE=str(locations), CYDAW_BANKS_REGISTRY=str(registry / "banks.json"),
                           CYDAW_SAMPLES_SETTINGS=str(scratch / "samples.settings"), CYDAW_TEST_VIRTUAL_AUDIO="1", CYDAW_SINGLE_VIEWPORT="1")
        environment.pop("CYDAW_BANKS_DIR", None)
        process = launch(args.exe, environment)
        if not need({"cmd": "status"}, "status").get("speakersSilenced"):
            raise RuntimeError("the session is not silent")
        need({"cmd": "set_language", "code": "en"}, "language")
        need({"cmd": "sample_folders", "add": str(scratch / "Mine")}, "folder")
        places()
        slowest = max(library(place=place)["frameMs"] for place in ("instrument", "effect", "preset", "model", "bank", "all"))
        for place in ("instrument", "effect", "preset", "model", "project", "bank", "sound", "all"):
            library(place=place)
            time.sleep(0.12)
            slowest = max(slowest, library()["slowestFrameMs"])
        # Two hundred: far from the seconds of a list read on the interface's
        # thread, and wide enough for a busy computer.
        check(slowest < 200.0, f"no frame held up from one place to the next (the slowest: {slowest:.0f} ms)")
        preset, sound = favourites()
        listening()
        loading()
        one_card_instruments(scratch)
        small_lists()
        presets_of_a_card()
        layers()
        close(process)
        process = launch(args.exe, environment)
        library(show=True, place="favourites")
        check(wait_for(lambda: set(library()["ids"]) == {preset, sound}, 30), "the favourites are kept from one session to the next")
        check(library(place="recent")["rows"] >= 3, "the recent things too")
    finally:
        if process is not None:
            close(process)
        shutil.rmtree(scratch, ignore_errors=True)
    print("PASS" if not failures else f"{len(failures)} failure(s)", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
