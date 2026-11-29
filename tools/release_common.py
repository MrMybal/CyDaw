"""Local CyInstaller release checks shared by Windows and Linux packaging."""
import hashlib
import json
import os
from pathlib import Path
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def verified_engine(engine, archive, platform):
    engine, archive = Path(engine).resolve(), Path(archive).resolve()
    pin = json.loads((ROOT / '.cyinstaller/engine.json').read_text(encoding='utf-8'))
    name = 'cyinstall-' + platform + '.zip'
    if archive.name != name or hashlib.sha256(archive.read_bytes()).hexdigest() != pin['archives'][name]:
        raise ValueError('CyInstaller archive differs from the verified release pin')
    suffix = '.exe' if platform == 'win-x64' else ''
    with zipfile.ZipFile(archive) as bundle:
        for binary in ('cyinstall' + suffix, 'cyinstall-ui' + suffix):
            path = engine.parent / binary
            if hashlib.sha256(path.read_bytes()).digest() != hashlib.sha256(bundle.read(binary)).digest():
                raise ValueError('CyInstaller executable differs from the verified archive: ' + binary)
    return engine


def release_environment():
    env = dict(os.environ)
    for name in ('CYINSTALLER_SIGNING_KEY', 'CYINSTALLER_ROTATE_FROM_KEY'):
        env.pop(name, None)
    return env


def verify_release(output, version, platform):
    output = Path(output)
    manifest = json.loads((output / 'cyinstaller.json').read_text(encoding='utf-8'))
    update = json.loads((output / 'update.json').read_text(encoding='utf-8'))
    if manifest['app']['id'] != 'mrmybal.cydaw' or manifest['signing'] != {'mode': 'github'}:
        raise ValueError('Unexpected application identity or update trust policy')
    if (manifest['app']['name'] != 'CyDaw'
            or manifest['install']['default_dir'] != {
                'user': '{programs}/{app.name}', 'machine': '{programfiles}/{app.name}'}
            or manifest['install']['allow_custom_dir'] is not True):
        raise ValueError('Keep the CyDaw folder name, existing parents and custom directory choice')
    if update['version'] != version:
        raise ValueError('Application/update version mismatch')
    if list(output.glob('*.sig')):
        raise ValueError('GitHub-only releases must not advertise detached signatures')
    for line in (output / 'SHA256SUMS.txt').read_text(encoding='utf-8').splitlines():
        expected, name = line.split('  ', 1)
        if Path(name).name != name or hashlib.sha256((output / name).read_bytes()).hexdigest() != expected:
            raise ValueError('Release checksum mismatch: ' + name)
    for suffix in ('.zip', '-portable-payload.zip', '-portable.zip'):
        path = output / ('CyDaw-' + version + '-' + platform + suffix)
        with zipfile.ZipFile(path) as bundle:
            if bundle.testzip() is not None:
                raise ValueError('Corrupt application archive: ' + path.name)
            managed = suffix == '-portable.zip'
            if any(name.startswith('_cyinstall/') for name in bundle.namelist()) != managed:
                raise ValueError('Portable engine metadata layout mismatch: ' + path.name)
    return dict(version=version, platform=platform, output=str(output), verified=True)
