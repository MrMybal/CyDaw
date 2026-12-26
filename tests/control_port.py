"""What the test scripts share to talk to a CyDAW they started: a port nobody
else uses, answers read whole, and errors that say what went wrong.

    from control_port import exchange, free_port, needs, skip

The scripts are run from anywhere (python tests/v2_xxx_check.py): Python puts
their own folder on its path, which is where this file is.
"""
from __future__ import annotations

import atexit
import importlib
import json
import os
import shutil
import socket
import sys
import tempfile

def _settings_of_their_own() -> None:
    """Run by hand, a test's sessions do not write in the settings of whoever
    runs it: they have their own, as ctest gives them. Only where the banks are
    is told (a few tests play them)."""
    theirs = os.environ.get("APPDATA", "")
    if os.name != "nt" or "test-sandbox" in theirs:
        return
    own = tempfile.mkdtemp(prefix="cydaw-test-settings-")
    atexit.register(shutil.rmtree, own, ignore_errors=True)
    for name, folder in (("APPDATA", "Roaming"), ("LOCALAPPDATA", "Local")):
        os.environ[name] = os.path.join(own, folder)
        os.makedirs(os.path.join(os.environ[name], "CyDAW"))
    try:
        with open(os.path.join(theirs, "CyDAW", "Locations.json"), encoding="utf-8") as file:
            banks = json.load(file)["folders"]["banks"]
    except (OSError, ValueError, KeyError, TypeError):
        return
    with open(os.path.join(os.environ["APPDATA"], "CyDAW", "Locations.json"), "w", encoding="utf-8") as file:
        json.dump({"format": "CyDAW Locations", "version": 1, "folders": {"banks": banks}}, file)


_settings_of_their_own()

# What CTest reads as "skipped" (SKIP_RETURN_CODE): something this computer
# does not have, not a failure of CyDAW.
SKIPPED = 77


class ControlPortError(ValueError):
    """The port answers, but not as CyDAW's control port does."""


def skip(reason: str) -> None:
    print("SKIPPED", reason, flush=True)
    raise SystemExit(SKIPPED)


def needs(module: str, package: str | None = None):
    """A Python package only some tests use, imported; the test is skipped without it."""
    try:
        return importlib.import_module(module)
    except ImportError:
        skip(f"the Python package {package or module} is not installed ({sys.executable})")


def _is_free(port: int) -> bool:
    # Both questions: a program bound to every address leaves 127.0.0.1 free
    # to bind on Windows, and would then share the port's connections.
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.settimeout(0.5)
        if probe.connect_ex(("127.0.0.1", port)) == 0:
            return False
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        try:
            probe.bind(("127.0.0.1", port))
        except OSError:
            return False
    return True


def free_port(preferred: int) -> int:
    """`preferred`, or a free one when another program has it."""
    if _is_free(preferred):
        return preferred
    for _ in range(20):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        if _is_free(port):
            print(f"port {preferred} is used by another program: {port} instead", flush=True)
            return port
    raise ControlPortError(f"port {preferred} is taken and no other one is free")


def read_answer(connection: socket.socket, port: int) -> dict:
    """One line of JSON, whole."""
    data = bytearray()
    while not data.endswith(b"\n"):
        try:
            chunk = connection.recv(1 << 20)
        except socket.timeout:
            raise ControlPortError(f"no complete answer on port {port} in {connection.gettimeout():g} s "
                                   f"({len(data)} bytes came)") from None
        if not chunk:
            break
        data += chunk
    if not data.strip():
        raise ControlPortError(f"port {port} closed the connection without an answer: CyDAW stopped, or another "
                               "program holds this port")
    try:
        answer = json.loads(data.decode("utf-8"))
    except ValueError:
        raise ControlPortError(f"port {port} answered something else than CyDAW's JSON, another program holds it? "
                               f"{bytes(data[:80])!r}") from None
    if not isinstance(answer, dict) or "ok" not in answer:
        raise ControlPortError(f"port {port} answered JSON that is not CyDAW's: {str(answer)[:80]}")
    return answer


def exchange(port: int, command: dict, timeout: float = 120.0, connect: float = 5.0) -> dict:
    """One command, one answer. OSError when nothing listens (CyDAW is still starting)."""
    with socket.create_connection(("127.0.0.1", port), timeout=connect) as connection:
        connection.settimeout(timeout)
        connection.sendall((json.dumps(command) + "\n").encode("utf-8"))
        return read_answer(connection, port)
