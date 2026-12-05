"""Deploy and run portable assistant suites on one selected Android device."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import secrets
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial", required=True)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    adb = [args.adb, "-s", args.serial]

    def run(*command):
        return subprocess.run([*adb, *command], capture_output=True, text=True,
                              encoding="utf-8", errors="replace", timeout=60, check=True).stdout

    remote = "/data/local/tmp/cydaw-mcp080-" + secrets.token_hex(8)
    gateway = "cydaw_assistant_gateway_tests"
    tests = [(gateway, suite) for suite in (
        "discovery", "grep", "documentation", "security", "code", "parallel", "insight")]
    binaries = {gateway: args.build / gateway}
    for suite in ("core", "resource", "documentation", "optional_core", "insight", "code_mode"):
        name = f"cymcp_{suite}_tests"
        if (args.build / "sdk" / name).is_file():
            binaries[name] = args.build / "sdk" / name
            tests.append((name,))
    run("shell", "mkdir", remote)
    try:
        for name, path in binaries.items():
            run("push", str(path), f"{remote}/{name}")
            run("shell", "chmod", "700", f"{remote}/{name}")

        def execute(test):
            output = run("shell", "env", f"TMPDIR={remote}", f"{remote}/{test[0]}", *test[1:])
            return {"test": " ".join(test), "passed": True, "output": output.strip()}

        with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as executor:
            results = list(executor.map(execute, tests))
        print(json.dumps({"tests": results}, indent=2))
    finally:
        for name in binaries:
            subprocess.run([*adb, "shell", "rm", "-f", f"{remote}/{name}"],
                           capture_output=True, timeout=10, check=False)
        subprocess.run([*adb, "shell", "rmdir", remote], capture_output=True, timeout=10, check=False)


if __name__ == "__main__":
    main()
