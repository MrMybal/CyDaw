"""The semantic search worker answers CyDAW only: it makes its token, tells it
on its own output, and closes a connection that brings another one.

A stand-in for the model: neither torch nor transformers is needed.

    python tests/clap_worker_check.py
"""
from __future__ import annotations

import json
import socket
import subprocess
import sys
from pathlib import Path

COMPANION = Path(__file__).resolve().parents[1] / "tools" / "companion"

WORKER = """
import sys
sys.path.insert(0, sys.argv[1])
from pathlib import Path
from cydaw_companion import clap_worker

class Clap:
    device, dimension, rate, fast, agreement = "cpu", 512, 48000, False, 1.0
    def __init__(self, folder, device): pass

clap_worker.Clap = Clap
clap_worker.handle = lambda clap, request: {"ok": True, "op": request.get("op")}
raise SystemExit(clap_worker.serve(Path("."), "cpu", 20.0))
"""

failures = 0


def check(okay: bool, what: str) -> None:
    global failures
    print("ok  " if okay else "FAIL", what, flush=True)
    failures += not okay


def session(lines: list[bytes]) -> tuple[dict, list[dict], int]:
    """What the worker says at start, its answers, its exit code."""
    process = subprocess.Popen([sys.executable, "-B", "-c", WORKER, str(COMPANION)], stdout=subprocess.PIPE)
    try:
        hello = json.loads(process.stdout.readline())
        answers = []
        with socket.create_connection(("127.0.0.1", hello["port"]), timeout=10) as connection:
            reader = connection.makefile("rb")
            for line in lines:
                line = line.replace(b"@TOKEN@", hello["token"].encode("ascii"))
                try:
                    connection.sendall(line + b"\n")
                    answer = reader.readline()
                except OSError:
                    break
                if not answer:
                    break
                answers.append(json.loads(answer))
        return hello, answers, process.wait(timeout=20)
    finally:
        if process.poll() is None:
            process.kill()


def main() -> int:
    first, answers, code = session([b'{"op": "text", "id": 7, "token": "@TOKEN@"}', b'{"op": "shutdown", "token": "@TOKEN@"}'])
    check(len(first["token"]) == 64, "the worker makes a token of 32 random bytes")
    check(answers[:1] == [{"ok": True, "op": "text", "id": 7}] and code == 0, f"with it, requests are answered ({answers}, {code})")
    second, answers, code = session([b'{"op": "text", "token": "0000"}'])
    check(answers == [] and code == 1, f"another token: closed unanswered ({answers}, {code})")
    check(second["token"] != first["token"], "each worker has its own")
    _, answers, code = session([b'{"op": "text"}'])
    check(answers == [] and code == 1, "no token: closed unanswered")
    _, answers, code = session([b'["text"]'])
    check(answers == [] and code == 1, "not an object: closed unanswered")
    help_text = subprocess.run([sys.executable, "-B", "-m", "cydaw_companion", "clap-worker", "--help"], cwd=COMPANION,
                               capture_output=True, text=True, timeout=60)
    check(help_text.returncode == 0 and "--token" not in help_text.stdout, "no token on the command line, which every program can read")
    print("failures:", failures)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
