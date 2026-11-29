"""Validate a same-version packaging correction using real isolated installers.

No receipts are edited. Run on Windows or under Xvfb on Linux. --original is the
unaltered previous packaging of the SAME application version, not a fake version.
"""
import argparse
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import tempfile
import zipfile

from cyinstaller_release_check import port, rpc, sha, wait


def run(args):
    windows = os.name == 'nt'
    platform = 'win-x64' if windows else 'linux-x64'
    exe = 'CyDAW 2.exe' if windows else 'CyDaw'
    cli_name = 'cyinstall.exe' if windows else 'cyinstall'
    release, original = args.release.resolve(), args.original.resolve()
    metadata = json.loads((release / 'update.json').read_text(encoding='utf-8'))
    version = metadata['version']
    assert json.loads((original / 'update.json').read_text(encoding='utf-8'))['version'] == version
    setup_name = 'CyDaw-' + version + '-' + platform + '-setup' + ('.exe' if windows else '.run')
    checks = []
    args.output.mkdir(parents=True, exist_ok=True)

    def passed(label):
        checks.append(label)
        args.output.joinpath('checks.json').write_text(json.dumps(dict(
            platform=platform, version=version, checks=checks), indent=2) + '\n', encoding='utf-8')
        print('PASS', label, flush=True)

    with tempfile.TemporaryDirectory(prefix='cydaw-paths-') as temporary:
        work = Path(temporary).resolve()
        sandbox = work / 'sandbox'; sandbox.mkdir()
        home = sandbox if windows else sandbox / 'home'; home.mkdir(exist_ok=True)
        feed = work / 'feed'
        shutil.copytree(release, feed / 'MrMybal/CyDaw' / ('v' + version))
        token = secrets.token_hex(32)
        env = dict(os.environ, CYI_SANDBOX=str(sandbox), CYI_RELEASES_DIR=str(feed),
            APPDATA=str(sandbox / 'AppData'), LOCALAPPDATA=str(sandbox / 'LocalAppData'),
            HOME=str(home), USERPROFILE=str(home), XDG_CONFIG_HOME=str(home / '.config'),
            XDG_DATA_HOME=str(home / '.local/share'), XDG_CACHE_HOME=str(home / '.cache'),
            XDG_STATE_HOME=str(home / '.local/state'), CYDAW_CONTROL_TOKEN=token,
            CYDAW_NO_RECOVERY='1', CYDAW_TEST_VIRTUAL_AUDIO='1', CYDAW_SINGLE_VIEWPORT='1')

        def setup(source, scope='user', destination=None, codes=(0,)):
            command = [str(source / setup_name), '--silent', '--scope', scope, '--set', 'associate_files=false']
            if destination is not None: command += ['--dir', str(destination)]
            result = subprocess.run(command, env=env, capture_output=True, timeout=900)
            assert result.returncode in codes, (result.returncode, result.stdout[-3000:], result.stderr[-3000:])

        def engine(root, *arguments, scope='user', codes=(0,)):
            result = subprocess.run([str(root / '_cyinstall' / cli_name), '--json', '--scope', scope,
                *map(str, arguments)], env=env, capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=900)
            events = [json.loads(line) for line in result.stdout.splitlines() if line.startswith('{')]
            final = [e for e in events if e.get('type') == 'result']
            assert result.returncode in codes and final, (arguments, result.returncode, result.stdout[-4000:], result.stderr[-2000:])
            return final[-1]

        def start(root, label):
            address = port()
            with (args.output / (label + '-app.log')).open('wb') as log:
                process = subprocess.Popen([str(root / exe), '--silent', '--hidden', '--control-port=' + str(address)],
                    env=env, stdout=log, stderr=log)
                try:
                    state = wait(lambda: rpc(address, token, 'updates'), label + ' startup', timeout=180)
                    assert state['applicationVersion'] == version and state['managed'], state
                    rpc(address, token, 'quit')
                    assert process.wait(timeout=30) == 0
                finally:
                    if process.poll() is None: process.terminate(); process.wait(timeout=10)

        def default(scope):
            if scope == 'machine': return sandbox / ('ProgramFiles' if windows else 'opt') / 'CyDaw'
            return (sandbox / 'LocalAppData/Programs' if windows else home / '.local/opt') / 'CyDaw'

        def integration(root, scope):
            receipt = json.loads((root / '_cyinstall/app-install.json').read_text(encoding='utf-8'))
            assert receipt['app_id'] == 'mrmybal.cydaw' and Path(receipt['install_dir']) == root
            if windows:
                import winreg
                hive = 'HKLM' if scope == 'machine' else 'HKCU'
                key = 'Software/CyInstaller-Sandbox/' + hive + '/Software/Microsoft/Windows/CurrentVersion/Uninstall/mrmybal.cydaw'
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key.replace('/', '\\'), 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as handle:
                    assert winreg.QueryValueEx(handle, 'DisplayName')[0] == 'CyDaw'
                    assert Path(winreg.QueryValueEx(handle, 'InstallLocation')[0]) == root
                assert list(sandbox.rglob('CyDaw.lnk')), 'Product-named shortcut missing'
            else:
                registries = list(sandbox.rglob('registry.json'))
                assert any('"CyDaw"' in p.read_text() and 'DisplayName' in p.read_text() for p in registries)
                shortcuts = list(sandbox.rglob('*.desktop'))
                assert any('Name=CyDaw' in p.read_text() and str(root) in p.read_text() for p in shortcuts)
            return receipt

        for scope in ('user', 'machine'):
            for custom in (False, True):
                label = scope + ('-custom' if custom else '-default')
                destination = work / ('Chosen é ' + scope) if custom else default(scope)
                setup(release, scope, destination if custom else None)
                receipt = integration(destination, scope)
                engine(destination, 'verify', scope=scope)
                start(destination, label)
                personal = Path(receipt['paths']['config']) / 'path-check.ini'
                assert personal.resolve().is_relative_to(work)
                personal.parent.mkdir(parents=True, exist_ok=True); personal.write_text('keep settings')
                before = sha(destination / '_cyinstall/app-install.json')
                engine(destination, 'check', scope=scope)
                engine(destination, 'update', '--apply', scope=scope)
                assert sha(destination / '_cyinstall/app-install.json') == before
                engine(destination, 'uninstall', '--clean', '--keep', 'config,data', '--yes', scope=scope)
                assert not (destination / exe).exists() and personal.read_text() == 'keep settings'
                passed(label + ': actual setup, product labels, startup, same-version updater and data-preserving uninstall')

        legacy = default('user').with_name('CyDaw-CyInstaller')
        setup(original)
        assert (legacy / exe).is_file()
        old_receipt = json.loads((legacy / '_cyinstall/app-install.json').read_text(encoding='utf-8'))
        personal = Path(old_receipt['paths']['config']) / 'legacy.ini'
        personal.parent.mkdir(parents=True, exist_ok=True); personal.write_text('original settings')
        before = sha(legacy / '_cyinstall/app-install.json')
        engine(legacy, 'check'); engine(legacy, 'update', '--apply')
        setup(release, codes=(18,))
        assert sha(legacy / '_cyinstall/app-install.json') == before and not (default('user') / exe).exists()
        start(legacy, 'existing-suffixed')
        passed('existing suffixed installation stays recorded in place; same-version check/setup never silently relocates it')
        engine(legacy, 'uninstall', '--clean', '--keep', 'config,data', '--yes')
        # Uninstall may retain unowned files: use a genuinely empty root.
        migrated = work / 'Reinstalled CyDaw'
        setup(release, destination=migrated)
        engine(migrated, 'verify'); start(migrated, 'migrated')
        assert personal.read_text() == 'original settings'
        engine(migrated, 'uninstall', '--clean', '--keep', 'config,data', '--yes')
        passed('supported uninstall/reinstall into an empty chosen folder preserves existing settings without editing records')

        portable = work / 'Portable original'
        with zipfile.ZipFile(release / ('CyDaw-' + version + '-' + platform + '-portable.zip')) as archive:
            for entry in archive.infolist():
                path = Path(entry.filename); assert not path.is_absolute() and '..' not in path.parts
                archive.extract(entry, portable)
                if not windows and not entry.is_dir(): (portable / path).chmod((entry.external_attr >> 16) & 0o777 or 0o644)
        data = portable / 'UserData/config/personal.ini'; data.parent.mkdir(parents=True, exist_ok=True); data.write_text('portable state')
        moved = work / 'Portable moved é'; portable.rename(moved)
        engine(moved, 'verify'); engine(moved, 'check'); engine(moved, 'update', '--apply')
        start(moved, 'portable-moved')
        assert (moved / data.relative_to(portable)).read_text() == 'portable state'
        passed('corrected autonomous portable verifies, updates/checks and starts after a complete Unicode folder move')
    args.output.joinpath('checks.json').write_text(json.dumps(dict(
        platform=platform, version=version, checks=checks, complete=True), indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('release', 'original', 'output'): parser.add_argument('--' + name, type=Path, required=True)
    run(parser.parse_args())
