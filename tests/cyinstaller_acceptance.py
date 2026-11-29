"""Exercise real CyDaw setups and the installed CyInstaller engine in its official sandbox.

Requires two releases made from actual 0.79.0 and 0.79.1 application builds.
No real installation, user data or GitHub release is modified.
"""
import argparse
import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import subprocess
import time
import winreg

from v2_assistant_check import free_port

ROOT = Path(__file__).resolve().parents[1]
K = C.WinDLL("kernel32", use_last_error=True)
U = C.WinDLL("user32", use_last_error=True)
K.OpenProcess.argtypes = [W.DWORD, W.BOOL, W.DWORD]
K.OpenProcess.restype = W.HANDLE
K.QueryFullProcessImageNameW.argtypes = [W.HANDLE, W.DWORD, W.LPWSTR, C.POINTER(W.DWORD)]
K.CloseHandle.argtypes = [W.HANDLE]


def processes(executable, relocated=False):
    values = (W.DWORD * 8192)()
    needed = W.DWORD()
    if not C.WinDLL("psapi").EnumProcesses(values, C.sizeof(values), C.byref(needed)):
        raise C.WinError(C.get_last_error())
    matches = []
    for pid in values[:needed.value // C.sizeof(W.DWORD)]:
        handle = K.OpenProcess(0x1000, False, pid)
        if not handle:
            continue
        try:
            name = C.create_unicode_buffer(32768)
            size = W.DWORD(len(name))
            if K.QueryFullProcessImageNameW(handle, 0, name, C.byref(size)):
                path = Path(name.value)
                if path == executable or (relocated and path.name == executable.name and path.parent.name.startswith("cyinstall-")):
                    matches.append(pid)
        finally:
            K.CloseHandle(handle)
    return matches


def close_windows(pid):
    callback_type = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    U.GetWindowThreadProcessId.argtypes = [W.HWND, C.POINTER(W.DWORD)]
    U.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]

    @callback_type
    def visit(window, _):
        owner = W.DWORD()
        U.GetWindowThreadProcessId(window, C.byref(owner))
        if owner.value == pid:
            U.PostMessageW(window, 0x10, 0, 0) # WM_CLOSE, using the normal save/cancel path.
        return True

    U.EnumWindows(visit, 0)
    # Automated CyDaw sessions render on their own desktop. Enumerate that
    # desktop without switching to it, and message only this exact process.
    U.OpenDesktopW.argtypes = [W.LPCWSTR, W.DWORD, W.BOOL, W.DWORD]
    U.OpenDesktopW.restype = W.HANDLE
    U.EnumDesktopWindows.argtypes = [W.HANDLE, callback_type, W.LPARAM]
    U.CloseDesktop.argtypes = [W.HANDLE]
    desktop = U.OpenDesktopW('CyDAW-automation', 0, False, 0x0081)
    if desktop:
        try: U.EnumDesktopWindows(desktop, visit, 0)
        finally: U.CloseDesktop(desktop)


def updater_windows(app_pid):
    # The Windows engine relocates its UI. Match our app id AND our own caller PID,
    # so concurrent CyInstaller tests for other products are never touched.
    command = ('Get-CimInstance Win32_Process -Filter "Name=\'cyinstall-ui.exe\'" | '
        f"Where-Object {{ $_.CommandLine -match '(?:^| )--wait-pid {int(app_pid)}(?: |$)' "
        "-and $_.CommandLine -match '(?:^| )--app mrmybal\\.cydaw(?: |$)' } | "
        "Select-Object -ExpandProperty ProcessId | ConvertTo-Json -Compress")
    p = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
                       capture_output=True, text=True, check=True, timeout=15, creationflags=0x08000000)
    result = json.loads(p.stdout) if p.stdout.strip() else []
    return result if isinstance(result, list) else [result]


def wait(condition, description, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            result = condition()
            if result:
                return result
        except (OSError, ValueError):
            pass
        time.sleep(0.1)
    raise AssertionError("Timed out: " + description)


def remote(port, token, command, **arguments):
    with socket.create_connection(("127.0.0.1", port), timeout=3) as peer:
        peer.settimeout(60) # Saving a real instrument project may take longer than connecting.
        peer.sendall((json.dumps(dict(arguments, cmd=command, token=token)) + "\n").encode())
        with peer.makefile("rb") as stream:
            reply = json.loads(stream.readline())
    assert reply["ok"], reply
    return reply.get("result")


class Session:
    def __init__(self, executable, env, *arguments):
        self.port = free_port()
        self.token = secrets.token_hex(32)
        self.env = dict(env, CYDAW_CONTROL_TOKEN=self.token)
        self.process = subprocess.Popen([executable, "--silent", f"--control-port={self.port}", *arguments],
                                        env=self.env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    def request(self, command, **arguments):
        return remote(self.port, self.token, command, **arguments)

    def updates(self):
        return self.request("updates")

    def ready(self, version):
        state = wait(lambda: self.updates().get("confirmed") and self.updates(), "managed startup confirmation")
        assert state["managed"] and state["applicationVersion"] == version, state
        return state

    def stop(self):
        if self.process.poll() is None:
            self.request("quit")
        assert self.process.wait(timeout=15) == 0
        self.process.communicate(timeout=3)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(args):
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=args.resume_apply) # Never erase an earlier test installation.
    sandbox, releases = work / "sandbox", work / "releases"
    sandbox.mkdir(exist_ok=args.resume_apply)
    env = dict(os.environ, CYI_SANDBOX=str(sandbox), CYI_RELEASES_DIR=str(releases),
               APPDATA=str(sandbox / "AppData"), LOCALAPPDATA=str(sandbox / "LocalAppData"),
               CYDAW_NO_RECOVERY="1", CYDAW_TEST_VIRTUAL_AUDIO="1")
    reports = json.loads((work / "progress.json").read_text())["checks"] if args.resume_apply else []
    if args.resume_apply:
        assert reports[-1] == "update refuses an application that cannot close without losing work"

    def checked(name, condition=True):
        assert condition, name
        reports.append(name)
        (work / "progress.json").write_text(json.dumps({"checks": reports}, indent=2), encoding="utf-8")
        print("PASS " + name, flush=True)

    def engine(exe, *arguments, expected=(0,), environment=env):
        p = subprocess.run([exe, "--json", *arguments], env=environment, capture_output=True,
                           text=True, encoding="utf-8", errors="replace", timeout=900)
        result = {}
        for line in p.stdout.splitlines():
            try:
                event = json.loads(line)
                if event.get("type") == "result":
                    result = event
            except ValueError:
                pass
        assert p.returncode in expected, (arguments, p.returncode, p.stdout[-6000:], p.stderr)
        assert result.get("code") == p.returncode, (arguments, result)
        return result

    def setup_run(exe, *arguments, expected=0):
        # The Windows graphical setup supports --silent, but not CLI --json/--no-launch.
        p = subprocess.run([exe, "--silent", *arguments], env=env, capture_output=True,
                           text=True, encoding="utf-8", errors="replace", timeout=900)
        assert p.returncode == expected, (arguments, p.returncode, p.stdout, p.stderr)

    # Mirror the VC++ runtime actually installed on this test host into the sandbox registry.
    actual_env = dict(os.environ)
    actual_env.pop("CYI_SANDBOX", None)
    actual_env.pop("CYI_RELEASES_DIR", None)
    runtime = engine(args.engine, "prereq", "check", "--manifest", ROOT / ".cyinstaller/cyinstaller.json", environment=actual_env)
    installed_version = runtime["prerequisites"][0]["found_version"]
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER,
            r"Software\CyInstaller-Sandbox\HKLM\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64") as key:
        winreg.SetValueEx(key, "Version", 0, winreg.REG_SZ, installed_version)

    base = releases / "MrMybal/CyDaw/v0.79.0"
    latest = releases / "MrMybal/CyDaw/v0.79.1"
    if not args.resume_apply:
        shutil.copytree(args.baseline, base)
    install = sandbox / "LocalAppData/Programs/CyDaw-CyInstaller"
    receipt = sandbox / "LocalAppData/CyInstaller/apps/mrmybal.cydaw/receipt.json"
    cli = install / "_cyinstall/cyinstall.exe"
    ui = install / "_cyinstall/cyinstall-ui.exe"
    app = install / "CyDAW 2.exe"
    setup = base / "CyDaw-0.79.0-win-x64-setup.exe"
    config = sandbox / "AppData/CyDAW/Assistant/mcp-settings.json"
    bank = sandbox / "LocalAppData/CyDAW/Banks/personal.dat"
    project = sandbox / "Documents/CyDAW/Preserved session.cydaw"
    if not args.resume_apply:
        for path, contents in ((config, b'{"profile":"protected","keep":true}'), (bank, b"personal library")):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(contents)
        project.parent.mkdir(parents=True)
        occupied = sandbox / "LocalAppData/Programs/Occupied"
        occupied.mkdir(parents=True)
        (occupied / "keep.txt").write_text("keep")
        setup_run(setup, "--dir", occupied, expected=2)
        checked("occupied destination refused without touching existing files", (occupied / "keep.txt").read_text() == "keep")
        setup_run(setup, "--dir", install, "--set", "associate_files=false")
        checked("offline user setup created the real engine and receipt", cli.is_file() and ui.is_file() and receipt.is_file())
        checked("existing settings and library preserved", config.read_bytes() == b'{"profile":"protected","keep":true}' and bank.read_bytes() == b"personal library")
    engine(cli, "config", "set", "auto_check", "false")
    old = Session(app, env)
    try:
        old.ready("0.79.0")
        if not args.resume_apply:
            old.request("add_midi_track", name="Preserved track")
            old.request("save_project", path=str(project))
            preserved = {path: digest(path) for path in (config, bank, project)}
            checked("installed CyDaw starts and saves a real project")

            shutil.copytree(args.release, latest)
            metadata = latest / "update.json"
            original = metadata.read_bytes()
            altered = json.loads(original)
            altered["severity"] = "critical"
            metadata.write_text(json.dumps(altered), encoding="utf-8")
            engine(cli, "check", expected=(4,))
            metadata.write_bytes(original)
            checked("invalid update signature rejected before application changes")
            offered = engine(cli, "check", expected=(100,))
            checked("signed newer release discovered", offered["latest_version"] == "0.79.1")
            old.request("updates", action="check")
            manual = wait(lambda: old.updates().get("code") == 100 and old.updates(), "explicit check with auto_check disabled")
            checked("application manual check ignores the automatic interval", manual["result"]["latest_version"] == "0.79.1")

            old.request("updates", action="open")
            ui_pid = wait(lambda: updater_windows(old.process.pid), "CyInstaller update window")[0]
            time.sleep(0.8)
            checked("opening the updater window leaves CyDaw usable", old.process.poll() is None and old.request("status") is not None)
            close_windows(ui_pid)
            wait(lambda: ui_pid not in updater_windows(old.process.pid), "Later / close updater window")
            checked("Later preserves the running application and installed version", old.process.poll() is None and json.loads(receipt.read_text())["version"] == "0.79.0")

            payload = latest / "CyDaw-0.79.1-win-x64.zip"
            original_payload = payload.read_bytes()
            payload.write_bytes(original_payload + b"corrupt")
            engine(cli, "update", "--download-only", expected=(4,))
            payload.write_bytes(original_payload)
            checked("invalid payload hash rejected and data preserved", all(digest(p) == h for p, h in preserved.items()))
            engine(cli, "update", "--download-only", expected=(102,))
            checked("engine downloaded and verified the update")
            offline = releases.with_name("releases-offline")
            releases.rename(offline)
            try:
                cached = engine(cli, "check", expected=(100, 102))
                checked("offline result explicitly identified as cached", cached.get("offline") is True)
            finally:
                offline.rename(releases)

            # Do not force away unsaved work when the updater requests normal closure.
            old.request("add_midi_track", name="Unsaved update test")
            close_windows(old.process.pid)
            time.sleep(0.6)
            checked("normal close preserves an unsaved session until its save prompt is answered", old.process.poll() is None)
            engine(cli, "update", "--apply", expected=(7,))
            checked("update refuses an application that cannot close without losing work",
                    old.process.poll() is None and json.loads(receipt.read_text())["version"] == "0.79.0"
                    and all(digest(p) == h for p, h in preserved.items()))
        else:
            assert json.loads(receipt.read_text())["version"] == "0.79.0"
            old.request("open_project", path=str(project))
            wait(lambda: not old.request("status").get("opening", False), "reopen preserved project")
            preserved = {path: digest(path) for path in (config, bank, project)}
        old.request("save_project", path=str(project))
        preserved[project] = digest(project)

        new_port = free_port()
        relaunch_arguments = subprocess.list2cmdline(["--silent", f"--control-port={new_port}"])
        updating = subprocess.Popen([cli, "--json", "update", "--apply", "--wait-pid", str(old.process.pid),
                                     "--relaunch", "--relaunch-args", relaunch_arguments],
                                    env=old.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        old.stop() # Saved session; equivalent to accepting normal closure.
        out, err = updating.communicate(timeout=900)
        assert updating.returncode == 0, (out.decode(errors="replace")[-2500:], err.decode(errors="replace"))
        new_status = wait(lambda: remote(new_port, old.token, "updates").get("confirmed")
                          and remote(new_port, old.token, "updates"), "healthy updated application", 45)
        checked("real update and relaunch with --cy-updated-from", new_status["updatedFrom"] == "0.79.0" and new_status["applicationVersion"] == "0.79.1")
        checked("healthy startup confirmed by the application", not (receipt.parent / "startup.json").exists())
        new_pid = wait(lambda: processes(app), "relaunched process identity")[0]
        wait(lambda: not remote(new_port, old.token, "updates")["busy"], "startup checks complete")
        remote(new_port, old.token, "updates", action="open")
        new_ui = wait(lambda: updater_windows(new_pid), "relocated updater window tracked")[0]
        checked("relocated updater remains tracked", remote(new_port, old.token, "updates")["busy"])
        try:
            remote(new_port, old.token, "updates", action="open")
        except AssertionError:
            pass
        else:
            raise AssertionError("A second updater window was accepted")
        checked("concurrent updater windows refused")
        close_windows(new_ui)
        wait(lambda: not remote(new_port, old.token, "updates")["busy"], "relocated window closed")
        remote(new_port, old.token, "quit")
        wait(lambda: not processes(app), "updated application closed")
        checked("settings, library and real project survived update", all(digest(p) == h for p, h in preserved.items()))
        engine(cli, "verify")
        engine(cli, "rollback")
        checked("real rollback restored the previous application", json.loads(receipt.read_text())["version"] == "0.79.0")

        # A second update deliberately receives no healthy-start confirmation.
        engine(cli, "update", "--apply")
        for _ in range(3):
            engine(cli, "startup", expected=(0,))
        failed = Session(app, env)
        assert failed.process.wait(timeout=30) == 0
        failed.process.communicate(timeout=3)
        rollback_ui = wait(lambda: updater_windows(failed.process.pid), "103 startup rollback window")[0]
        checked("code 103 relayed to CyInstaller and application closed normally")
        close_windows(rollback_ui)
        wait(lambda: rollback_ui not in updater_windows(failed.process.pid), "rollback window closed")
        engine(cli, "rollback")

        # Missing metadata never creates a receipt or falls back to a global executable.
        missing = receipt.with_suffix(".saved")
        receipt.rename(missing)
        broken = Session(app, env)
        try:
            state = wait(lambda: broken.updates().get("state") == "repair_required" and broken.updates(), "missing receipt reported")
            checked("missing receipt requires repair without recreating metadata", state["code"] == 11 and not receipt.exists())
        finally:
            broken.stop()
            missing.rename(receipt)
        disabled = cli.with_suffix(".disabled")
        cli.rename(disabled)
        broken = Session(app, env)
        try:
            state = wait(lambda: broken.updates(), "missing installed engine")
            checked("missing engine requires repair", state["state"] == "repair_required" and not state["managed"])
        finally:
            broken.stop()
            disabled.rename(cli)

        setup_run(setup, expected=18)
        checked("repeated setup recognizes the managed installation")
        engine(cli, "uninstall", "--clean", "--keep", "config,data", "--yes")
        checked("uninstall preserves settings, libraries and personal projects", all(digest(p) == h for p, h in preserved.items()))
        checked("managed program removed", not app.exists() and not receipt.exists())
        wait(lambda: not install.exists() or not any(install.iterdir()), "empty installation destination")
        setup_run(latest / "CyDaw-win-x64-websetup.exe", "--dir", install, "--set", "associate_files=false")
        checked("web setup installs from the signed release source in the official sandbox",
                json.loads(receipt.read_text())["version"] == "0.79.1")
        engine(cli, "uninstall", "--clean", "--keep", "config,data", "--yes")
    finally:
        if old.process.poll() is None:
            old.process.terminate()
            old.process.communicate(timeout=10)
    (work / "report.json").write_text(json.dumps({"passed": len(reports), "checks": reports,
        "baseline": "0.79.0", "updated": "0.79.1", "sandbox": str(sandbox),
        "resumed_after_download": args.resume_apply}, indent=2) + "\n", encoding="utf-8")
    print(f"{len(reports)} CyInstaller acceptance checks passed", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=ROOT.parent / "CyInstaller/build/bin/Release/cyinstall.exe")
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--release", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--resume-apply", action="store_true", help="Resume the recorded sandbox after download and graceful-close checks")
    run(parser.parse_args())
