"""Repackage a verified release at the same version without compiling CyDaw.

Use native Windows or Linux with the pinned CyInstaller engine. The output must
be new. On WSL, keep TMPDIR and output on a native filesystem (tmpfs is suitable).
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

from release_common import ROOT, release_environment, verified_engine, verify_release


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def repackage(args):
    source, output = args.source.resolve(), args.output.resolve()
    assert source != output and not output.exists(), 'Use a fresh output directory'
    engine = verified_engine(args.engine, args.engine_archive, args.platform)
    old = json.loads((source / 'cyinstaller.json').read_text(encoding='utf-8'))
    manifest = json.loads((ROOT / '.cyinstaller/cyinstaller.json').read_text(encoding='utf-8'))
    # This helper permits only the folder-default correction. Keep identity,
    # trust, user paths, integration and all other manifest policy intact.
    expected = json.loads(json.dumps(old))
    expected['install']['default_dir'] = {
        'user': '{programs}/{app.name}', 'machine': '{programfiles}/{app.name}'}
    assert manifest == expected, 'Unexpected policy change; review before repackaging'
    metadata = json.loads((source / 'update.json').read_text(encoding='utf-8'))
    version = metadata['version']
    verify_release_source = metadata['assets'][args.platform]['payload']
    archive = source / verify_release_source['file']
    assert archive.name == verify_release_source['file']
    assert digest(archive) == verify_release_source['sha256']
    assert archive.stat().st_size == verify_release_source['size']
    names = ('CyDAW 2.exe', 'cydawctl.exe', 'CyDAWPluginWorker.exe') if args.platform == 'win-x64' else (
        'CyDaw', 'cydawctl', 'CyDAWPluginWorker')
    with tempfile.TemporaryDirectory(prefix='cydaw-repackage-') as temporary:
        payload = Path(temporary) / 'payload'
        with zipfile.ZipFile(archive) as bundle:
            assert bundle.testzip() is None
            for entry in bundle.infolist():
                path = Path(entry.filename)
                assert not path.is_absolute() and '..' not in path.parts
                assert not entry.filename.startswith('_cyinstall/')
                bundle.extract(entry, payload)
                if args.platform == 'linux-x64' and not entry.is_dir():
                    (payload / path).chmod((entry.external_attr >> 16) & 0o777 or 0o644)
        original = {name: digest(payload / name) for name in names}
        documentation = payload / 'Documentation'
        assert (documentation / 'DocData/build-info.json').is_file()
        shutil.rmtree(documentation)
        shutil.copytree(ROOT / 'Documentation', documentation)
        if args.platform == 'linux-x64':
            for name in names:
                (payload / name).chmod(0o755)
            for source_name, target in (('LINUX_VALIDATION.md', 'README-LINUX.md'),
                                        ('LINUX_VALIDATION.fr.md', 'LISEZ-MOI-LINUX.md')):
                shutil.copy2(ROOT / 'docs' / source_name, payload / target)
        subprocess.run([str(engine), '--json', 'release', '--manifest', str(ROOT / '.cyinstaller/cyinstaller.json'),
            '--changelog', str(ROOT / 'CHANGELOG.md'), '--app-dir', str(payload), '--version', version,
            '--platform', args.platform, '--out', str(output)], env=release_environment(), check=True)
        verify_release(output, version, args.platform)
        for suffix in ('.zip', '-portable-payload.zip', '-portable.zip'):
            with zipfile.ZipFile(output / ('CyDaw-' + version + '-' + args.platform + suffix)) as bundle:
                assert all(hashlib.sha256(bundle.read(name)).hexdigest() == value for name, value in original.items())
        proof = dict(version=version, platform=args.platform, application_recompiled=False,
                     source_payload_sha256=digest(archive), native_sha256=original, verified=True)
        print(json.dumps(proof), flush=True)
        if args.report:
            args.report.write_text(json.dumps(proof, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('source', 'output', 'engine', 'engine-archive'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--platform', choices=('win-x64', 'linux-x64'), required=True)
    parser.add_argument('--report', type=Path)
    repackage(parser.parse_args())
