"""Hardware controllers in the software, with MIDI ports made for the test.

    python tests/v2_surfaces_check.py --exe "<CyDAW 2.exe>" [--port 47872]

Hidden and silent; no MIDI port and no sound card of the machine is opened.

* Fine controls: a CC pair, an NRPN, a pitch bend and a system exclusive
  message moved on the hardware are each learnt as one control, move their
  target finely, and are answered the same way.
* A motor fader surface (Mackie Control) with its profile: faders, touch,
  V-Pots, buttons, banks, displays, transport, meters; both ways.
* Ready-made profiles: proposed by the port's name, applied only when asked;
  a device saved as a profile, exported, imported with its assignments.
* A port unplugged and plugged again: heard and answered again by itself.

Exit code 0 when all hold.
"""
from __future__ import annotations

import argparse
import json
import sys
import time

from hidden_session import HiddenSession

failures: list[str] = []


def check(condition: bool, message: str) -> None:
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)


SURFACE, KNOBS, FADERS = "Sim Mackie Control", "Sim Knobs", "Sim 16n"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=47872)
    options = parser.parse_args()
    s = HiddenSession(options.exe, options.port, f"{SURFACE};{KNOBS};{FADERS}")

    def ctl(action: str, **fields) -> dict:
        return s.need("controllers", action=action, **fields)

    def raw(name: str, kind: str) -> str:
        return next(d["id"] for d in ctl("status")["raw"] if d["name"] == name and d["kind"] == kind)

    def track(name: str) -> dict:
        return next(t for t in s.need("status")["midiTracks"] if t["name"] == name)

    def near(name: str, key: str, value: float, within: float) -> bool:
        return bool(s.until(lambda: abs(float(track(name)[key]) - value) <= within))

    try:
        for index in range(1, 11):
            s.need("add_midi_track", name=f"T{index}")
        s.until(lambda: any(d["name"] == SURFACE for d in ctl("status")["raw"]))

        # ---- Fine controls ----
        source = raw(KNOBS, "midi-in")
        answer = raw(KNOBS, "midi-out")
        ctl("set_raw", device=source, enabled=True)
        ctl("set_raw", device=answer, enabled=True)
        ctl("add_virtual", name="Fine", input=source, output=answer)
        fine = next(d["id"] for d in ctl("status")["virtual"] if d["name"] == "Fine")

        def learn(target: str, moves: list[list[str]]) -> dict:
            """The control made by moving something of the hardware: each move
            is what the hardware sends for it, all at once."""
            ctl("learn", target=target)
            for move in moves:
                s.say(KNOBS, *move)
                time.sleep(0.03)
            made = s.until(lambda: next((a for a in ctl("status")["assignments"] if a["target"] == target), None))
            ctl("learn", on=False)
            if not made:
                return {}
            device = next(d for d in ctl("status")["virtual"] if d["id"] == made["device"])
            return next(c for c in device["controls"] if c["id"] == made["control"])

        pair = learn("strip/1/volume", [[f"b0 07 {v:02x}", f"b0 27 {(v * 13) % 128:02x}"] for v in range(40, 60)])
        check(pair.get("sourceAddress") == "cc14/1/7", f"a controller sent in two halves is one fine control ({pair.get('sourceAddress')})")
        nrpn = learn("strip/2/volume", [["b0 63 02", "b0 62 2c", f"b0 06 {v:02x}", f"b0 26 {(v * 7) % 128:02x}"] for v in range(30, 50)])
        check(nrpn.get("sourceAddress") == "nrpn/1/300", f"an NRPN is one control, by its number ({nrpn.get('sourceAddress')})")
        bend = learn("strip/3/volume", [[f"e2 {(v * 5) % 128:02x} {v:02x}"] for v in range(40, 60)])
        check(bend.get("sourceAddress") == "pb/3", f"a pitch bend is a fine control ({bend.get('sourceAddress')})")
        sysex = learn("strip/4/volume", [[f"f0 43 10 07 {v:02x} f7"] for v in range(20, 40)])
        check(str(sysex.get("sourceAddress", "")).startswith("sysex/"), f"a system exclusive message is a control ({sysex.get('sourceAddress')})")

        # Finely: two neighbouring values of a pair are two volumes.
        s.say(KNOBS, "b0 07 60", "b0 27 10")
        time.sleep(0.4)
        first = float(track("T1")["gainDb"])
        s.say(KNOBS, "b0 07 60", "b0 27 40")
        s.until(lambda: float(track("T1")["gainDb"]) != first, 3)
        second = float(track("T1")["gainDb"])
        check(0.0 < abs(second - first) < 0.35, f"its lower half counts ({first:.4f} then {second:.4f} dB)")
        # And back: the volume moved in CyDAW says itself in the same words.
        time.sleep(0.7)
        s.port_does(KNOBS, forget=True)
        for name in ("T1", "T2", "T3", "T4"):
            s.need("set_track", track=name, gainDb=-3.0)
        s.until(lambda: any(data.startswith("f0 43 10 07") for _, data in s.sent(KNOBS)))
        time.sleep(0.2)
        said = [data for _, data in s.sent(KNOBS)]
        check(any(d.startswith("b0 07") for d in said) and any(d.startswith("b0 27") for d in said), "the pair is answered with its two halves")
        check(any(d.startswith("b0 63 02") for d in said) and any(d.startswith("b0 06") for d in said), "the NRPN is answered as one")
        check(any(d.startswith("e2") for d in said), "the pitch bend is answered as one")
        check(any(d.startswith("f0 43 10 07") and d.endswith("f7") for d in said), "the system exclusive message is answered as one")

        # ---- The surface ----
        proposal = s.until(lambda: [p for p in ctl("profiles")["profiles"] if p["profile"] == "mackie-control"])
        check(bool(proposal), "the Mackie Control profile is shipped")
        check(all(d.get("protocol") != "mackie" for d in ctl("status")["virtual"]), "and applied to nothing by itself")
        s.port_does(SURFACE, forget=True)
        ctl("apply_profile", profile="mackie-control")
        device = next(d for d in ctl("status")["virtual"] if d.get("protocol") == "mackie")
        check(device["input"] == raw(SURFACE, "midi-in") and device["output"] == raw(SURFACE, "midi-out"),
              "asked for, it takes the port of that name, both ways")
        text = s.until(lambda: "".join(bytes.fromhex(d.replace(" ", ""))[7:-1].decode("ascii", "replace")
                                       for _, d in s.sent(SURFACE) if d.startswith("f0 00 00 66 14 12")))
        check(bool(text) and "T1" in text and "T8" in text, "its displays name the tracks")

        def got(prefix: str) -> bool:
            return bool(s.until(lambda: any(d.startswith(prefix) for _, d in s.sent(SURFACE)), 4))

        # A fader: touched, moved, let go.
        s.say(SURFACE, "90 68 7f", "e0 00 40")
        moved = s.until(lambda: float(track("T1")["gainDb"]) != -3.0, 4)
        level = float(track("T1")["gainDb"])
        s.say(SURFACE, "90 68 00")
        check(bool(moved) and abs(level + 24.0) < 0.1, f"a fader moves the volume of its track ({level:.2f} dB)")
        time.sleep(0.3)
        s.port_does(SURFACE, forget=True)
        s.need("set_track", track="T2", gainDb=-12.0)
        check(got("e1"), "a volume moved in CyDAW moves its motor fader")
        s.port_does(SURFACE, forget=True)
        s.say(SURFACE, "90 6a 7f")
        time.sleep(0.2)
        s.need("set_track", track="T3", gainDb=-20.0)
        time.sleep(0.5)
        check(not any(d.startswith("e2") for _, d in s.sent(SURFACE)), "a fader held is not pulled away from the hand")
        s.say(SURFACE, "90 6a 00")
        check(got("e2"), "let go, it goes where the volume is")
        # The V-Pot, its ring.
        s.port_does(SURFACE, forget=True)
        s.say(SURFACE, *(["b0 10 04"] * 5))
        check(bool(s.until(lambda: float(track("T1")["pan"]) > 0.05, 4)), "a V-Pot turned right pans right")
        check(got("b0 30"), "and its ring follows")
        # The buttons and their lights.
        s.say(SURFACE, "90 11 7f", "90 11 00")
        check(bool(s.until(lambda: track("T2")["muted"], 4)) and got("90 11 7f"), "MUTE mutes its track, and lights")
        s.say(SURFACE, "90 08 7f", "90 08 00")
        check(bool(s.until(lambda: track("T1")["solo"], 4)) and got("90 08 7f"), "SOLO the same")
        s.say(SURFACE, "90 08 7f", "90 08 00", "90 02 7f", "90 02 00")
        check(bool(s.until(lambda: track("T3")["armed"], 4)) and got("90 02 7f"), "REC arms it")
        s.say(SURFACE, "90 1b 7f", "90 1b 00")
        check(got("90 1b 7f"), "SELECT picks it, and lights")
        # Banks: the next eight.
        s.port_does(SURFACE, forget=True)
        s.say(SURFACE, "90 2f 7f", "90 2f 00")
        moved = s.until(lambda: int(ctl("surface")["bank"]) > 0, 4)
        strips = ctl("surface")["devices"][0]["strips"]
        check(bool(moved) and any(strip["track"] == "T10" for strip in strips), "BANK shows the next tracks")
        s.say(SURFACE, "90 2e 7f", "90 2e 00")
        check(bool(s.until(lambda: int(ctl("surface")["bank"]) == 0, 4)), "and comes back")
        # The transport.
        s.say(SURFACE, "90 5e 7f", "90 5e 00")
        check(bool(s.until(lambda: s.need("status")["playing"], 4)) and got("90 5e 7f"), "PLAY plays, and lights")
        s.say(SURFACE, "90 5d 7f", "90 5d 00")
        check(bool(s.until(lambda: not s.need("status")["playing"], 4)), "STOP stops")

        # Unplugged, plugged again: told everything again, heard again.
        s.port_does(SURFACE, plug=False)
        time.sleep(3.0)
        s.port_does(SURFACE, plug=True, forget=True)
        check(got("f0 00 00 66 14 12"), "plugged again, its displays are written again")
        s.need("set_track", track="T1", gainDb=-3.0)
        time.sleep(0.5)
        s.say(SURFACE, "90 68 7f", "e0 00 20", "90 68 00")
        check(bool(s.until(lambda: float(track("T1")["gainDb"]) < -10.0, 6)), "and its faders are heard again")

        # ---- Profiles, files ----
        profiles = {p["profile"]: p for p in ctl("profiles")["profiles"]}
        check("16n-faderbank" in profiles and "http" in profiles["16n-faderbank"].get("document", ""), "a brand's profile says which document it comes from")
        ctl("apply_profile", profile="16n-faderbank", input=raw(FADERS, "midi-in"), output=raw(FADERS, "midi-out"))
        s.say(FADERS, "b0 21 00")
        time.sleep(0.2)
        s.say(FADERS, "b0 21 7f")
        check(bool(s.until(lambda: float(track("T2")["gainDb"]) > 0.0, 4)), "its second fader is the second track's volume")
        kept = ctl("save_profile", device=fine, name="My fine knobs")
        check(kept["profile"].startswith("my/") and str(s.work) in kept["file"], "a device is kept as a profile of one's own")
        content = json.loads(open(kept["file"], encoding="utf-8").read())
        check(content.get("format") == "CyDAW controller" and len(content["device"]["controls"]) == 4, "which is a file one can read")
        path = s.work / "shared.json"
        ctl("export_virtual", device=fine, file=str(path))
        before = {d["id"] for d in ctl("status")["virtual"]}
        ctl("import_virtual", file=str(path), input=source, output=answer)
        added = [d for d in ctl("status")["virtual"] if d["id"] not in before]
        targets = sorted(a["target"] for a in ctl("status")["assignments"] if added and a["device"] == added[0]["id"])
        check(len(added) == 1 and len(added[0]["controls"]) == 4 and targets == [f"strip/{n}/volume" for n in range(1, 5)],
              f"exported and imported, a device has its rules and assignments again ({targets})")
        path.write_text('{"format": "something else"}', encoding="utf-8")
        check(bool(s.refused("controllers", action="import_virtual", file=str(path))), "another kind of file is refused")
        ctl("remove_profile", profile=kept["profile"])
        check(all(p["profile"] != kept["profile"] for p in ctl("profiles")["profiles"]), "a profile of one's own can go")
    except Exception as error:  # noqa: BLE001 - a test says what stopped it
        failures.append(str(error))
        print("FAIL", repr(error), flush=True)
    finally:
        s.quit()
    print(f"{len(failures)} failure(s)", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
