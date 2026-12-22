"""Nothing the user made is dropped without a question. Silent, isolated profile.

    python tests/v2_unsaved_work_check.py --exe "<CyDAW 2.exe>" [--port 47866]

* Foundry: closing a modified tab asks (cancel keeps it, discard closes it); the
  control port's close refuses it unless told to discard; a saved one closes at once.
* Quitting asks when only a Foundry session, or only a JSFX script, is unsaved, the
  project itself being clean; cancel stays.
* A project saved under a name with a dot in it keeps the whole name.
* A project file that cannot be replaced keeps what it held, and nothing is left beside it.
* Undo and redo mark a saved project modified.
* Windows closing the session is held back by unsaved work, with the question on screen, and
  not by a session with nothing to save.
* "Don't save" quits.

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
port = 47866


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


def foundry(**command) -> dict:
    return need({"cmd": "foundry", **command}, f"foundry {command.get('action')}")


def question(**command) -> dict:
    return need({"cmd": "question", **command}, "question")


def asked(expected: bool = True, **command) -> dict:
    """The question on screen, once it is there (or gone)."""
    state = question(**command)
    for _ in range(50):
        if state["open"] == expected:
            return state
        time.sleep(0.1)
        state = question()
    return state


def dirty() -> bool:
    return bool(need({"cmd": "status"}, "status")["dirty"])


def session_may_end(pid: int) -> bool:
    """What the application answers when Windows asks to close the session (its
    windows are on the hidden desktop of automated sessions)."""
    import ctypes
    import threading
    from ctypes import wintypes
    user = ctypes.WinDLL("user32", use_last_error=True)
    user.OpenDesktopW.restype = wintypes.HANDLE
    user.OpenDesktopW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    user.SetThreadDesktop.argtypes = [wintypes.HANDLE]
    user.CloseDesktop.argtypes = [wintypes.HANDLE]
    visit = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user.EnumDesktopWindows.argtypes = [wintypes.HANDLE, visit, wintypes.LPARAM]
    user.SendMessageTimeoutW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM, wintypes.UINT, wintypes.UINT,
                                         ctypes.POINTER(ctypes.c_size_t)]
    answers: list[int] = []
    errors: list[str] = []

    def ask() -> None:
        desktop = user.OpenDesktopW("CyDAW-automation", 0, False, 0x10000000)
        if not desktop or not user.SetThreadDesktop(desktop):
            errors.append(f"no hidden desktop ({ctypes.get_last_error()})")
            return
        windows: list[int] = []

        @visit
        def each(window, _):
            owner = wintypes.DWORD()
            user.GetWindowThreadProcessId(window, ctypes.byref(owner))
            if owner.value == pid:
                windows.append(window)
            return True

        user.EnumDesktopWindows(desktop, each, 0)
        for window in windows:
            answer = ctypes.c_size_t(1)
            if user.SendMessageTimeoutW(window, 0x0011, 0, 0, 2, 10_000, ctypes.byref(answer)):  # WM_QUERYENDSESSION
                answers.append(answer.value)
            user.SendMessageTimeoutW(window, 0x0016, 0, 0, 2, 10_000, ctypes.byref(answer))  # WM_ENDSESSION: it does not end

    thread = threading.Thread(target=ask)
    thread.start()
    thread.join(60)
    if errors or not answers:
        raise RuntimeError(errors[0] if errors else "the application's window was not found")
    return all(answers)


def make_tone(path: Path) -> None:
    with wave.open(str(path), "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(48_000)
        file.writeframes(b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 330 * n / 48_000))) for n in range(48_000)))


def main() -> int:
    global port
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--port", type=int, default=port)
    args = parser.parse_args()
    port = free_port(args.port)
    scratch = Path(tempfile.mkdtemp(prefix="cydaw-unsaved-check-"))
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
        tone = scratch / "tone.wav"
        make_tone(tone)

        # A name with a dot in it, whole.
        need({"cmd": "add_audio_track", "file": str(tone)}, "audio track")
        project = Path(need({"cmd": "save_project", "path": str(scratch / "Morceau v1.2")}, "save")["path"])
        check(project.name == "Morceau v1.2.cydaw" and project.exists(), f"the project keeps its whole name ({project.name})")
        check(not dirty(), "saved: nothing to save any more")

        # The arrangement's undo and redo are changes to save too.
        clips = need({"cmd": "arrangement_edit", "action": "select", "clips": [
            {"track": 0, "clip": need({"cmd": "list_audio_clips", "track": "tone"}, "clips")["clips"][0]["id"]}]}, "select")
        check(len(clips["selected"]) == 1, "the clip is picked")
        need({"cmd": "arrangement_edit", "action": "duplicate"}, "duplicate")
        need({"cmd": "save_project"}, "save")
        clean = not dirty()
        check(need({"cmd": "undo"}, "undo")["done"] and clean and dirty(), "an undo marks the saved project modified")
        need({"cmd": "save_project"}, "save")
        clean = not dirty()
        check(need({"cmd": "redo"}, "redo")["done"] and clean and dirty(), "a redo too")
        need({"cmd": "save_project"}, "save")

        # A file that cannot be replaced: what it held is still there, whole.
        before = project.read_bytes()
        need({"cmd": "set_tempo", "bpm": 133}, "tempo")
        if os.name == "nt":
            # Held open without letting anybody replace or delete it.
            with open(project, "rb"):
                answer = request({"cmd": "save_project"})
        else:
            project.parent.chmod(0o500)
            answer = request({"cmd": "save_project"})
            project.parent.chmod(0o700)
        after = project.read_bytes()
        check((not answer.get("ok") and after == before) or (answer.get("ok") and json.loads(after.decode("utf-8"))),
              f"a refused save leaves the former file whole ({answer.get('error', 'it was replaced')})")
        left = [entry.name for entry in scratch.iterdir() if entry.name.startswith("Morceau") and entry != project
                and entry.suffix not in (".bak",)]
        check(not left, f"nothing left beside it ({left})")
        need({"cmd": "save_project"}, "save")
        check(not dirty(), "the project is clean")

        if os.name == "nt":
            check(session_may_end(process.pid), "nothing to save: Windows may close the session")

        # A modified Foundry tab.
        need({"cmd": "app_mode", "mode": "foundry"}, "mode")
        foundry(action="open", file=str(tone))
        foundry(action="edit", op="select_all")
        state = foundry(action="process", name="gain", gainDb=-6.0)
        count = len(state["tabs"])
        check(state["tabs"][state["current"]]["dirty"], "a session modified in the Foundry")
        refused = request({"cmd": "foundry", "action": "close"})
        check(not refused.get("ok") or len(refused["result"]["tabs"]) == count, f"the port does not drop it silently ({refused.get('error')})")
        state = asked(ask="close_tab")
        check(state["open"] and {"save", "discard", "cancel"} <= set(state["answers"]), f"closing its tab asks ({state['text']})")
        state = asked(False, answer="cancel")
        check(not state["open"] and len(foundry(action="status")["tabs"]) == count, "cancel keeps it")

        state = asked(ask="quit")
        check(state["open"] and state["unsaved"] and not dirty(), f"quitting asks for it, the project being clean ({state['text']})")
        state = asked(False, answer="cancel")
        check(not state["open"] and process.poll() is None, "cancel stays")

        if os.name == "nt":
            may = session_may_end(process.pid)
            state = asked()
            check(not may and state["open"], f"unsaved work holds the session's end back, and asks ({state['text']})")
            asked(False, answer="cancel")

        asked(ask="close_tab")
        state = asked(False, answer="discard")
        left = foundry(action="status")["tabs"]
        check(not state["open"] and len(left) == count - 1, "discard closes it")
        state = question()
        check(not state["unsaved"], "nothing unsaved any more")

        # A script written in a tab's effects: it goes with the tab.
        foundry(action="new", name="Script")
        foundry(action="processing", op="jsfx", script="source", source="desc:Test\n@sample\nspl0*=0.5;\n")
        refused = request({"cmd": "foundry", "action": "close"})
        check(not refused.get("ok"), f"the port does not drop a tab's script ({refused.get('error')})")
        state = asked(ask="close_tab")
        check(state["open"], f"closing the tab asks for its script ({state['text']})")
        state = asked(False, answer="cancel")
        check(not state["open"] and len(foundry(action="status")["tabs"]) == count, "cancel keeps the tab")
        asked(ask="close_tab")
        asked(False, answer="discard")
        for _ in range(20):
            if len(foundry(action="status")["tabs"]) == count - 1:
                break
            time.sleep(0.05)
        check(len(foundry(action="status")["tabs"]) == count - 1 and not question()["unsaved"], "discard closes it")

        # A script only.
        need({"cmd": "jsfx", "action": "new"}, "jsfx")
        need({"cmd": "jsfx", "action": "source", "source": "desc:Test\n@sample\nspl0*=0.5;\n"}, "source")
        state = asked(ask="quit")
        check(state["open"] and state["unsaved"], f"quitting asks for a script ({state['text']})")
        asked(False, answer="cancel")
        check(process.poll() is None, "cancel stays")

        # And quits when told to drop everything.
        state = asked(ask="quit")
        end = time.monotonic() + 20
        while process.poll() is None and time.monotonic() < end:
            try:
                if question()["open"]:
                    question(answer="discard")
            except (OSError, RuntimeError):
                pass
            time.sleep(0.2)
        check(process.poll() == 0, f"\"don't save\" quits (exit {process.poll()})")
    finally:
        if process.poll() is None:
            try:
                request({"cmd": "quit"})
                process.wait(timeout=20)
            except (OSError, subprocess.TimeoutExpired):
                process.kill()
                process.wait(timeout=10)
        shutil.rmtree(scratch, ignore_errors=True)
    print(f"{len(failures)} failures" if failures else "unsaved work: all checks hold", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
