"""A hidden, silent session of CyDAW 2 for the tests that play hardware: its
MIDI ports are made up (CYDAW_TEST_MIDI_PORTS), its sound card is the loopback
one, its settings are in a folder of its own. Nothing of the machine is opened.
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

from control_port import exchange, free_port


class HiddenSession:
    def __init__(self, exe: str, port: int, ports: str, synth: str = "", size: str = "1600x1000", language: str = "en") -> None:
        self.work = Path(tempfile.mkdtemp(prefix="cydaw-hardware-"))
        for name in ("Roaming", "Local", "Temp"):
            (self.work / name).mkdir()
        # What it writes goes there too, not in the person's documents.
        folders = {key: str(self.work / "Documents" / key) for key in ("soundModels", "devices", "pluginExports", "presets", "mixes",
                                                                       "foundry", "processings", "controllers", "cache")}
        (self.work / "locations.json").write_text(json.dumps({"format": "CyDAW Locations", "version": 1, "folders": folders}), encoding="utf-8")
        self.port = free_port(port)
        environment = dict(os.environ, APPDATA=str(self.work / "Roaming"), LOCALAPPDATA=str(self.work / "Local"),
                           TEMP=str(self.work / "Temp"), TMP=str(self.work / "Temp"), CYDAW_TEST_VIRTUAL_AUDIO="loopback",
                           CYDAW_TEST_MIDI_PORTS=ports, CYDAW_TEST_MIDI_SYNTH=synth, CYDAW_NO_RECOVERY="1", CYDAW_SINGLE_VIEWPORT="1",
                           CYDAW_VIRTUAL_IO_FILE=str(self.work / "virtual-io.json"),
                           CYDAW_LOCATIONS_FILE=str(self.work / "locations.json"))
        environment.pop("CYDAW_CONTROL_TOKEN", None)
        self.process = subprocess.Popen([str(Path(exe).resolve()), f"--control-port={self.port}", "--hidden", f"--language={language}",
                                         f"--window-size={size}"], env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                        stderr=subprocess.DEVNULL)
        end = time.monotonic() + 90
        while True:
            try:
                self.request({"cmd": "ping"})
                break
            except OSError:
                if time.monotonic() > end or self.process.poll() is not None:
                    self.process.kill()
                    raise RuntimeError("the session does not answer") from None
                time.sleep(0.2)
        settings = self.need("audio_settings")
        if "test only" not in str(settings.get("type")):
            self.quit()
            raise RuntimeError(f"not the loopback card: {settings.get('type')}")

    def request(self, command: dict) -> dict:
        return exchange(self.port, command, 120)

    def need(self, cmd: str, **fields) -> dict:
        answer = self.request({"cmd": cmd, **fields})
        if not answer.get("ok"):
            raise RuntimeError(f"{cmd} {fields}: {answer.get('error')}")
        return answer.get("result") or {}

    def refused(self, cmd: str, **fields) -> str:
        """Why it is refused; empty when it is not."""
        answer = self.request({"cmd": cmd, **fields})
        return "" if answer.get("ok") else str(answer.get("error"))

    # ---- The simulated MIDI ports -------------------------------------------------------------
    def port_does(self, name: str, **fields) -> dict:
        return self.need("controllers", action="simulated_port", port=name, **fields)

    def say(self, name: str, *messages: str) -> None:
        self.port_does(name, say=list(messages), count=0)

    def sent(self, name: str) -> list[tuple[float, str]]:
        """What the port got: when (ms), and its bytes in hexadecimal."""
        return [(float(at), bytes.fromhex(data).hex(" ")) for at, data in self.port_does(name).get("sent", [])]

    def until(self, wanted, seconds: float = 8.0):
        """What `wanted` gives as soon as it is true (or its last answer)."""
        end = time.monotonic() + seconds
        while True:
            answer = wanted()
            if answer or time.monotonic() > end:
                return answer
            time.sleep(0.05)

    def quit(self) -> None:
        try:
            self.request({"cmd": "quit"})
            self.process.wait(20)
        except Exception:  # noqa: BLE001 - a test ends whatever happens
            self.process.kill()
        shutil.rmtree(self.work, ignore_errors=True)
