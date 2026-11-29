"""Build a complete GitHub-mode CyInstaller release locally, without signing keys."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

import package_v2_test as portable
from release_common import verified_engine, release_environment, verify_release

ROOT = Path(__file__).resolve().parents[1]


def release(engine, build, output, engine_archive, previous=None, engine_source=None, sign_command=None):
    engine, build, output = (Path(p).resolve() for p in (engine, build, output))
    verified_engine(engine, engine_archive, 'win-x64')
    if output.exists() and any(output.iterdir()):
        raise ValueError('Use an empty release output directory: ' + str(output))
    if not engine.is_file() or not engine.with_name("cyinstall-ui.exe").is_file():
        raise ValueError("Use a trusted CyInstaller CLI with its matching UI beside it")
    manifest = ROOT / ".cyinstaller/cyinstaller.json"
    subprocess.run([engine, "manifest", "validate", manifest], check=True)
    with tempfile.TemporaryDirectory(prefix="cydaw-release-") as temporary:
        archive = portable.package(build, Path(temporary) / "portable", alpha=True)
        payload = Path(temporary) / "payload"
        payload.mkdir()
        with zipfile.ZipFile(archive) as bundle:
            for entry in bundle.infolist():
                parts = Path(entry.filename).parts
                relative = Path(*parts[1:])
                if len(parts) < 2 or relative.is_absolute() or ".." in relative.parts:
                    raise ValueError("Invalid portable payload entry")
                destination = payload / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(bundle.read(entry))
        if (payload / "_cyinstall").exists():
            raise ValueError("The engine must create _cyinstall; it must not be in the application payload")
        for runtime in ('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll'):
            if not (payload / runtime).is_file():
                raise ValueError('Missing application-local Microsoft runtime: ' + runtime)
        runtime_notices = payload / 'Licenses/Microsoft-VC-Runtime'
        runtime_notices.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / '.cyinstaller/assets/VC-Runtime-NOTICE.txt', runtime_notices / 'NOTICE.txt')
        engine_source = Path(engine_source or ROOT.parent / "CyInstaller").resolve()
        notices = payload / "Licenses/CyInstaller"
        notices.mkdir(parents=True)
        shutil.copy2(engine_source / "LICENSE", notices / "LICENSE")
        shutil.copytree(engine_source / "licenses", notices / "dependencies")
        revision = subprocess.check_output(["git", "-c", f"safe.directory={engine_source.as_posix()}",
            "-C", engine_source, "rev-parse", "HEAD"], text=True).strip()
        engine_version = subprocess.check_output([engine, "--version"], text=True).strip()
        (notices / "SOURCE.json").write_text(json.dumps({"version": engine_version, "revision": revision,
            "source": "https://github.com/MrMybal/CyInstaller"}, indent=2) + "\n", encoding="utf-8")
        arguments = [engine, "--json", "release", "--manifest", manifest,
                     "--changelog", ROOT / "CHANGELOG.md", "--app-dir", payload,
                     "--version", portable.version(), "--platform", "win-x64", "--out", output]
        if previous:
            arguments.extend(("--previous", Path(previous).resolve()))
        if sign_command:
            arguments.extend(("--sign-command", sign_command))
        subprocess.run(arguments, check=True, env=release_environment())
    # Inspect the actual generated archive and verify all release files before delivery.
    with zipfile.ZipFile(output / f"CyDaw-{portable.version()}-win-x64.zip") as bundle:
        if bundle.testzip() is not None or "CyDAW 2.exe" not in bundle.namelist() or "cydawctl.exe" not in bundle.namelist():
            raise ValueError("Incomplete or corrupt application payload")
        if any(name.startswith("_cyinstall/") for name in bundle.namelist()):
            raise ValueError("Application payload contains installer-owned metadata")
    for line in (output / "SHA256SUMS.txt").read_text().splitlines():
        expected, name = line.split("  ", 1)
        with (output / name).open("rb") as stream:
            actual = hashlib.file_digest(stream, "sha256").hexdigest()
        if actual != expected:
            raise ValueError("Release checksum mismatch: " + name)
    print(json.dumps(verify_release(output, portable.version(), 'win-x64')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--engine-archive", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--previous", type=Path)
    parser.add_argument("--engine-source", type=Path)
    parser.add_argument("--sign-command", help="Optional publisher Authenticode command, passed to CyInstaller")
    args = parser.parse_args()
    release(args.engine, args.build_dir, args.output, args.engine_archive, args.previous, args.engine_source, args.sign_command)


if __name__ == "__main__":
    main()
