"""A hardware synth played by an instrument track (the External Synth card),
with a MIDI port and a synth made for the test.

    python tests/v2_external_synth_check.py --exe "<CyDAW 2.exe>" [--port 47873]

Hidden and silent; no MIDI port and no sound card of the machine is opened: the
synth answers each note with a click, 7.5 ms later, in the inputs of the
loopback card.

* The card in the instrument's place, which stays underneath; refused on an
  audio track.
* Its channel, bank and program, sent when chosen, when asked and when the port
  comes back; then the knobs that were set.
* A knob by its name, automated: its message; an NRPN whole.
* Notes on the clock's time, evenly; let go when the transport stops.
* The MIDI clock, start, stop and place of the song, only on its own port.
* The latency measured, then compensated: what comes back is where the other
  tracks are, in an export made in real time.
* An export faster than the music refused, by name; a bounce in real time.
* Saved and opened again; the synth's file kept, exported, imported.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import json
import sys
import time

from hidden_session import HiddenSession
from v2_transport_check import read_wav, write_clicks

failures: list[str] = []
RATE = 48_000
SYNTH, OTHER = "Sim Synth", "Sim Other"
LATENCY = 7.5


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


def onsets(samples: list[float], level: float, apart: float) -> list[float]:
    """When each sound louder than `level` starts, in seconds."""
    found: list[float] = []
    for index, value in enumerate(samples):
        if abs(value) > level and (not found or index / RATE - found[-1] > apart):
            found.append(index / RATE)
    return found


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=47873)
    options = parser.parse_args()
    s = HiddenSession(options.exe, options.port, f"{SYNTH};{OTHER}", f"{SYNTH};{LATENCY}")

    def synth(action: str, track="Hardware", **fields) -> dict:
        return s.need("external_synth", track=track, action=action, **fields)

    def said(port: str = SYNTH) -> list[str]:
        return [data for _, data in s.sent(port)]

    def quiet(port: str = SYNTH, seconds: float = 0.35) -> None:
        """Until nothing is being sent, then nothing is remembered."""
        count = -1
        while count != (count := len(s.sent(port))):
            time.sleep(seconds)
        s.port_does(port, forget=True)

    def playing() -> bool:
        return bool(s.need("status")["playing"])

    try:
        s.need("set_tempo", bpm=120)
        s.need("add_midi_track", name="Hardware")
        # On a track that plays nothing yet, alone.
        s.need("insert_device", track="Hardware", key="external-synth")
        check(synth("status")["on"], "a track that plays nothing yet can play one")
        s.need("remove_track", track="Hardware")
        s.need("add_midi_track", name="Hardware", instrument="opale-instrument")
        before = s.need("get_track_graph", track="Hardware")["nodes"]

        # ---- The card ----
        write_clicks(s.work / "clicks.wav", RATE, 4.0, [0.5 * n for n in range(8)])
        s.need("add_audio_track", file=str(s.work / "clicks.wav"))
        audio = s.need("status")["audioTracks"][0]["name"]
        check("instrument" in s.refused("insert_device", track=audio, key="external-synth"), "refused on an audio track, which says why")
        s.need("insert_device", track="Hardware", key="external-synth")
        state = synth("status")
        nodes = s.need("get_track_graph", track="Hardware")["nodes"]
        check(state["on"] and len(nodes) == len(before) + 1, "on an instrument track, it takes the instrument's place, which stays underneath")
        check(bool(s.refused("insert_device", track="Hardware", key="external-synth")), "one a track")
        check(bool(state["knobs"]) and state["synth"]["name"] != "", f"it starts with the standard controls ({len(state['knobs'])} knobs)")
        check(not any(knob["set"] for knob in state["knobs"]), "none of them set yet")

        # ---- Program and knobs ----
        synth("set", port=SYNTH, channel=3, bankHigh=1, bankLow=2, program=9)
        s.until(lambda: any(data == "c2 09" for data in said()))
        sent = said()
        first = [data for data in sent if data[:2] in ("b2", "c2")][:3] if sent else []
        check(synth("status")["port"]["open"] and first == ["b2 00 01", "b2 20 02", "c2 09"], f"its bank and program, on its channel ({first})")
        check(not any(data.startswith("b2") and data[:5] not in ("b2 00", "b2 20") for data in sent), "none of the knobs nobody set")
        quiet()
        content = {"format": "CyDAW external synth", "version": 1, "name": "Test synth", "programs": {"count": 64, "names": ["Init", "Bass"]},
                   "parameters": [{"name": "Cutoff", "group": "Filter", "address": "cc/74", "default": 100},
                                  {"name": "Fine", "group": "Filter", "address": "nrpn/300"},
                                  {"name": "Wave", "group": "Oscillator", "address": "cc/70", "values": [{"name": "Saw", "value": 0}, {"name": "Square", "value": 64}]}]}
        synth("synth", content=content)
        check([knob["name"] for knob in synth("status")["knobs"]] == ["Cutoff", "Fine", "Wave"], "a synth's file names its knobs")
        quiet()
        synth("knob", name="Cutoff", value=33)
        check(bool(s.until(lambda: "b2 4a 21" in said())), "a knob turned is its message")
        synth("knob", name="Fine", value=1000)
        s.until(lambda: any(data.startswith("b2 06 07") for data in said()))
        time.sleep(0.2)
        text = " / ".join(said())
        check("b2 63 02" in text and "b2 62 2c" in text and "b2 06 07" in text and "b2 26 68" in text, f"an NRPN whole ({text[-70:]})")
        synth("knob", name="Wave", value=60)
        check(synth("status")["knobs"][2]["text"] == "Square", "a named value reads by its name")
        labels = [t["label"] for t in s.need("controllers", action="targets", filter="Cutoff")["targets"]]
        check(any("Hardware" in label and "Cutoff" in label for label in labels), f"and by its name for the controllers ({labels[:2]})")
        listed = [p["label"] for p in s.need("list_parameters", track="Hardware")["parameters"] if "external.knob" in p["key"]]
        check(listed == ["Cutoff", "Fine", "Wave"], f"and in the track's settings, the places without a knob left out ({listed[:4]})")

        # Unplugged and back: program, then what was set.
        quiet()
        s.port_does(SYNTH, plug=False)
        check(bool(s.until(lambda: not synth("status")["port"]["open"])), "unplugged, it says so")
        s.port_does(SYNTH, plug=True, forget=True)
        s.until(lambda: "b2 4a 21" in said())
        sent = said()
        check("c2 09" in sent and "b2 4a 21" in sent and sent.index("c2 09") < sent.index("b2 4a 21"), "plugged again, it is given its program, then its knobs")
        quiet()
        synth("set", program=10)
        s.until(lambda: "c2 0a" in said())
        time.sleep(0.4)
        check("b2 4a 21" not in said(), "another program keeps its own sound: the knobs set before are not sent over it")

        # ---- Notes and the clock ----
        s.need("add_midi_clip", track="Hardware", name="notes", start=0, length=8)
        s.need("add_notes", track="Hardware", clip="notes", notes=[{"note": 60, "start": n, "length": 0.5, "velocity": 0.8} for n in range(8)])
        quiet()
        s.need("transport", position=0)
        s.need("transport", action="play")
        time.sleep(2.7)
        s.need("transport", action="stop")
        time.sleep(0.4)
        events = s.sent(SYNTH)
        starts = [at for at, data in events if data.startswith("92 3c") and not data.endswith(" 00")]
        ends = [at for at, data in events if data.startswith("82 3c") or (data.startswith("92 3c") and data.endswith(" 00"))]
        gaps = [b - a for a, b in zip(starts, starts[1:])]
        worst = max((abs(gap - 500.0) for gap in gaps), default=999.0)
        print(f"     {len(starts)} notes, the gap off by {worst:.2f} ms at most", flush=True)
        check(len(starts) >= 5 and worst < 6.0, "notes leave on the song's time, on its channel")
        check(len(ends) >= len(starts), "each is let go")
        check(not any(data in ("f8", "fa") for _, data in events), "no clock when it is not asked for")
        quiet()
        s.need("transport", position=0.25)
        s.need("transport", action="play")
        time.sleep(0.5)
        s.need("transport", action="stop")
        s.until(lambda: any(d.startswith("82 3c") or d == "92 3c 00" for d in said()), 3)
        held = sum(1 if d.startswith("92 3c") and not d.endswith(" 00") else -1 if d.startswith("82 3c") or d == "92 3c 00" else 0 for d in said())
        check(held <= 0, "stopped in the middle of a note, it is let go")

        synth("set", clock=True)
        time.sleep(0.6)
        s.port_does(SYNTH, forget=True)
        s.need("transport", position=0)
        s.need("transport", action="play")
        time.sleep(2.2)
        s.need("transport", action="stop")
        time.sleep(0.2)
        events = s.sent(SYNTH)
        order = [data[:2] for _, data in events if data[:2] in ("fa", "fb", "fc", "f2")]
        begun = next((at for at, data in events if data in ("fa", "fb")), 0.0)
        pulses = [at for at, data in events if data == "f8" and at >= begun]
        ended = next((at for at, data in events if data == "fc"), pulses[-1] if pulses else 0.0)
        during = [at for at in pulses if at <= ended]
        mean = (during[-1] - during[0]) / max(1, len(during) - 1) if len(during) > 2 else 0.0
        print(f"     {len(during)} pulses, one every {mean:.3f} ms, {order}", flush=True)
        check(order[:1] in (["fa"], ["f2"]) and "fc" in order, "started and stopped with the song")
        check(abs(mean - 60_000.0 / 120 / 24) < 0.25, "24 pulses a quarter note, at the tempo")
        check(not said(OTHER), "and nothing on a port nobody chose")
        s.port_does(SYNTH, forget=True)
        s.need("transport", position=2.0)
        s.need("transport", action="play")
        time.sleep(0.6)
        s.need("transport", action="stop")
        order = [data for data in said() if data[:2] in ("fa", "fb", "f2")]
        check(any(data.startswith("f2") for data in order) and "fb" in order, f"from the middle, it is told where, then to go on ({order})")
        # Off, then on again earlier in the song than where it was: its clock runs
        # at once (it waited for the song to be past the last pulse it had said).
        synth("set", clock=False)
        time.sleep(0.3)
        s.need("transport", position=0)
        s.port_does(SYNTH, forget=True)
        s.need("transport", action="play")
        synth("set", clock=True)
        time.sleep(0.8)
        s.need("transport", action="stop")
        pulses = said().count("f8")
        check(pulses >= 15, f"switched on again earlier in the song, its clock runs at once ({pulses} pulses)")
        synth("set", clock=False)

        # ---- Automation ----
        s.need("clear_notes", track="Hardware", clip="notes")
        binding = synth("status")["knobs"][0]["binding"]
        s.need("add_automation", track="Hardware", key=binding, points=[{"time": 0.0, "value": 0.0}, {"time": 1.0, "value": 127.0}])
        quiet()
        s.need("transport", position=0)
        s.need("transport", action="play")
        time.sleep(1.4)
        s.need("transport", action="stop")
        values = [int(data.split()[2], 16) for data in said() if data.startswith("b2 4a")]
        check(len(values) > 20 and values[-1] == 127 and values == sorted(values), f"automated, the knob moves by itself ({len(values)} values)")
        s.need("clear_automation", track="Hardware", key=binding)

        # ---- What comes back, when ----
        check(bool(s.refused("external_synth", track="Hardware", action="measure")), "no measure without the input it comes back through")
        inputs = [bus for bus in s.need("list_buses")["buses"] if bus["direction"] == "input"]
        synth("set", **{"return": inputs[0]["name"]})
        synth("measure")
        s.until(lambda: synth("status")["measure"]["state"] != "running", 15)
        state = synth("status")
        measured = float(state["latencyMs"])
        print(f"     measured {measured:.2f} ms, within {state['measure']['spreadMs']:.2f}", flush=True)
        # The spread is the machine's: a busy one wakes the port's thread late.
        check(state["measure"]["state"] == "done" and LATENCY < measured < 150.0, "the round trip is measured and kept")
        s.need("add_notes", track="Hardware", clip="notes", notes=[{"note": 60, "start": n + 0.5, "length": 0.25, "velocity": 0.8} for n in range(6)])
        mix = s.work / "mix.wav"
        s.need("transport", action="stop")
        s.need("export_mix", path=str(mix))
        s.until(lambda: mix.exists() and not s.need("status").get("exporting", False), 30)
        time.sleep(0.5)
        rate, _, samples = read_wav(mix)
        beats = onsets(samples, 0.05, 0.12)
        own = [at for at in beats if abs((at / 0.5) % 1.0) < 0.2 or (at / 0.5) % 1.0 > 0.8]
        back = [at for at in beats if at not in own]
        offsets = [at - round((at - 0.25) / 0.5) * 0.5 - 0.25 for at in back]
        reference = [at - round(at / 0.5) * 0.5 for at in own]
        aligned = [value - sum(reference) / max(1, len(reference)) for value in offsets]
        print(f"     rate {rate}; {len(own)} clicks of the other track, {len(back)} notes back, off by "
              f"{', '.join(f'{value * 1000:.2f}' for value in aligned)} ms", flush=True)
        check(len(back) >= 5 and max(abs(value) for value in aligned) < 0.004, "its sound is where the other track's is")

        # ---- Exports ----
        why = s.refused("render_arrangement", path=str(s.work / "fast.wav"))
        check("Hardware" in why and "real time" in why, f"an export faster than the music is refused, by name ({why[:60]}...)")
        check("Hardware" in s.refused("freeze_midi", track="Hardware", tail=0.2), "a freeze too")
        s.need("bounce_midi", track="Hardware", tail=0.3)
        rendered = s.until(lambda: next((t for t in s.need("status")["audioTracks"] if t["name"].startswith("Hardware")), None), 30)
        check(bool(rendered), "bounced in real time, it is an audio track")
        check(not s.refused("render_arrangement", path=str(s.work / "fast.wav")), "and the export then goes")
        s.need("return_to_midi", track=rendered["name"] if rendered else "Hardware")

        # ---- With the project, as files ----
        kept = synth("save_synth", name="My test synth")
        check(kept["synth"]["id"] == "my/My test synth", "the synth is kept as a file of one's own")
        shared = s.work / "shared synth.json"
        synth("export_synth", file=str(shared))
        check(json.loads(shared.read_text(encoding="utf-8"))["format"] == content["format"], "exported, it is a file to share")
        s.need("external_synth", action="import_synth", file=str(shared))
        check(bool(s.refused("external_synth", action="import_synth", file=str(mix))), "a file of another kind is refused")
        synth("knob", name="Cutoff", value=55)
        s.until(lambda: synth("status")["knobs"][0]["set"])
        project = s.work / "hardware.cydaw"
        s.need("save_project", path=str(project))
        s.need("new_project")
        quiet()
        s.need("open_project", path=str(project))
        opened = s.until(lambda: next((t for t in s.need("status")["midiTracks"] if t["name"] == "Hardware"), None))
        check(bool(opened), "opened again")
        s.until(lambda: "b2 4a 37" in said())
        state = synth("status")
        check((state["channel"], state["program"], state["bankHigh"], state["return"]["name"], round(state["latencyMs"], 2), state["synth"]["name"])
              == (3, 10, 1, inputs[0]["name"], round(measured, 2), "My test synth"), "with all its settings")
        check([knob["name"] for knob in state["knobs"]] == ["Cutoff", "Fine", "Wave"] and round(state["knobs"][0]["value"]) == 55, "and its knobs")
        check("c2 0a" in said() and "b2 4a 37" in said(), "its program and its knobs are sent")
        # Taken away: the instrument is back, the port let go.
        synth("remove")
        check(not synth("status")["on"] and len(s.need("get_track_graph", track="Hardware")["nodes"]) == len(before), "taken away, the instrument is back")
        s.need("undo")
        check(bool(s.until(lambda: synth("status")["on"] and synth("status")["port"]["id"].endswith(SYNTH), 4)), "undone, it is back on its port")
        check(not playing(), "nothing plays any more")
    except Exception as error:  # noqa: BLE001 - a test says what stopped it
        failures.append(str(error))
        print("FAIL", repr(error), flush=True)
    finally:
        s.quit()
    print(f"{len(failures)} failure(s)", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
