"""Test real release installers/portables with the real engine in isolated sandboxes.

The baseline contains actual earlier application binaries, repackaged locally with
the current GitHub-mode engine solely for update acceptance. It is never published.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import secrets
import shlex
import shutil
import signal
import socket
import subprocess
import tempfile
import time
import zipfile


def wait(action, description, timeout=90):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            result = action()
            if result:
                return result
        except (OSError, ValueError, AssertionError):
            pass
        time.sleep(.1)
    raise AssertionError('Timed out: ' + description)


def port():
    with socket.socket() as peer:
        peer.bind(('127.0.0.1', 0))
        return peer.getsockname()[1]


def sha(path):
    with Path(path).open('rb') as handle:
        return hashlib.file_digest(handle, 'sha256').hexdigest()


def running(executable):
    if os.name == 'nt':
        from cyinstaller_acceptance import processes
        return processes(executable)
    found = []
    for proc in Path('/proc').iterdir():
        try:
            if (proc / 'exe').resolve() == executable.resolve(): found.append(int(proc.name))
        except (OSError, ValueError): pass
    return found


def rpc(address, token, command, **arguments):
    with socket.create_connection(('127.0.0.1', address), timeout=3) as peer:
        peer.settimeout(60)
        peer.sendall((json.dumps(dict(cmd=command, token=token, **arguments)) + '\n').encode())
        result = json.loads(peer.makefile('rb').readline())
    assert result['ok'], result
    return result.get('result')


def run(args):
    windows = os.name == 'nt'
    platform = 'win-x64' if windows else 'linux-x64'
    exe_name = 'CyDAW 2.exe' if windows else 'CyDaw'
    engine_name = 'cyinstall.exe' if windows else 'cyinstall'
    baseline, release, output = (p.resolve() for p in (args.baseline, args.release, args.output))
    output.mkdir(parents=True, exist_ok=True)
    old_version = json.loads((baseline / 'update.json').read_text(encoding='utf-8'))['version']
    new_version = json.loads((release / 'update.json').read_text(encoding='utf-8'))['version']
    checks = []

    def passed(label):
        checks.append(label)
        (output / 'checks.json').write_text(json.dumps(dict(platform=platform, baseline=old_version,
            version=new_version, checks=checks), indent=2) + '\n', encoding='utf-8')
        print('PASS', label, flush=True)

    # A unique root avoids touching a real installation or another acceptance run.
    with tempfile.TemporaryDirectory(prefix='cydaw-release-acceptance-', ignore_cleanup_errors=True) as temporary:
        work = Path(temporary).resolve()
        sandbox, feed = work / 'sandbox', work / 'feed'
        sandbox.mkdir()
        home = sandbox if windows else sandbox / 'home'
        home.mkdir(exist_ok=True)
        old_feed = feed / 'MrMybal/CyDaw' / ('v' + old_version)
        new_feed = feed / 'MrMybal/CyDaw' / ('v' + new_version)
        shutil.copytree(baseline, old_feed)
        token = secrets.token_hex(32)
        env = dict(os.environ, CYI_SANDBOX=str(sandbox), CYI_RELEASES_DIR=str(feed),
            APPDATA=str(sandbox / 'AppData'), LOCALAPPDATA=str(sandbox / 'LocalAppData'),
            HOME=str(home), USERPROFILE=str(home), XDG_CONFIG_HOME=str(home / '.config'),
            XDG_DATA_HOME=str(home / '.local/share'), XDG_CACHE_HOME=str(home / '.cache'),
            XDG_STATE_HOME=str(home / '.local/state'), CYDAW_CONTROL_TOKEN=token,
            CYDAW_NO_RECOVERY='1', CYDAW_TEST_VIRTUAL_AUDIO='1', CYDAW_SINGLE_VIEWPORT='1')

        def engine(cli, *arguments, codes=(0,)):
            result = subprocess.run([str(cli), '--json', *map(str, arguments)], env=env,
                capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=900)
            events = [json.loads(line) for line in result.stdout.splitlines() if line.startswith('{')]
            final = [event for event in events if event.get('type') == 'result']
            assert result.returncode in codes and final and final[-1]['code'] == result.returncode, (
                arguments, result.returncode, result.stdout[-5000:], result.stderr[-2000:])
            return final[-1]

        def setup(file, destination, codes=(0,)):
            result = subprocess.run([str(file), '--silent', '--dir', str(destination), '--set',
                'associate_files=false'], env=env, capture_output=True, timeout=900)
            assert result.returncode in codes, (result.returncode, result.stdout[-3000:], result.stderr[-2000:])

        def extract(source, destination):
            with zipfile.ZipFile(source) as archive:
                assert archive.testzip() is None
                assert all(not Path(n).is_absolute() and '..' not in Path(n).parts for n in archive.namelist())
                archive.extractall(destination)
            if not windows:
                for name in ('CyDaw', 'cydawctl', 'CyDAWPluginWorker', 'CyInstallerUpdate', '_cyinstall/cyinstall', '_cyinstall/cyinstall-ui'):
                    path = destination / name
                    if path.exists(): path.chmod(0o755)

        setup_name = 'CyDaw-' + old_version + '-' + platform + '-setup' + ('.exe' if windows else '.run')
        installed = work / 'installed'
        occupied = work / 'occupied'; occupied.mkdir(); (occupied / 'keep').write_text('keep')
        setup(old_feed / setup_name, occupied, codes=(2,))
        assert (occupied / 'keep').read_text() == 'keep'
        passed('real offline setup refuses an occupied directory without changing its files')
        setup(old_feed / setup_name, installed)
        installed_cli = installed / '_cyinstall' / engine_name
        engine(installed_cli, 'verify')
        installed_bytes = {name: sha(installed / name) for name in (exe_name, '_cyinstall/app-install.json')}
        passed('real offline setup installs and verifies the earlier application and engine')

        # Test an installed update, then an independent moved portable against the same feed.
        for portable in (False, True):
            other = work / 'portable-other'
            if portable:
                # Restore a baseline installed copy, so a portable cannot silently update it.
                engine(installed_cli, 'rollback')
                installed_bytes = {name: sha(installed / name) for name in installed_bytes}
                archive = old_feed / ('CyDaw-' + old_version + '-' + platform + '-portable.zip')
                extract(archive, other)
                original = work / 'portable-original'; extract(archive, original)
                current = work / 'Portable moved é #'
                assert original.is_relative_to(work) and current.is_relative_to(work)
                original.rename(current)
                other_bytes = {name: sha(other / name) for name in (exe_name, '_cyinstall/app-install.json')}
            else:
                current = installed
            cli, app = current / '_cyinstall' / engine_name, current / exe_name
            receipt = current / '_cyinstall/app-install.json'
            if portable:
                personal = [current / 'UserData' / n for n in ('config/personal.ini', 'data/library.dat', 'Documents/personal.txt')]
            else:
                declared = json.loads(receipt.read_text(encoding='utf-8'))['paths']
                personal = [Path(declared['config']) / 'personal.ini', Path(declared['data']) / 'library.dat', home / 'Documents/CyDAW/personal.txt']
            for file, value in zip(personal, ('personal configuration', 'personal library', 'personal document')):
                assert file.resolve().is_relative_to(work)
                file.parent.mkdir(parents=True, exist_ok=True); file.write_text(value)
            saved = {p: sha(p) for p in personal}
            if not portable:
                installed_saved = dict(saved)
            engine(cli, 'config', 'set', 'auto_check', 'false')
            address = port()
            app_log = output / ('portable-baseline-app.log' if portable else 'installed-baseline-app.log')
            with app_log.open('wb') as stream:
                process = subprocess.Popen([str(app), '--silent', '--hidden', '--control-port=' + str(address)],
                    env=env, stdout=stream, stderr=stream)
            active_port = address
            try:
                try:
                    baseline_state = wait(lambda: rpc(address, token, 'updates'), 'earlier app starts', timeout=180)
                    assert baseline_state['applicationVersion'] == old_version, baseline_state
                except BaseException:
                    print('Baseline process:', process.pid, 'exit:', process.poll(), 'log:', app_log, flush=True)
                    raise
                if not portable:
                    wait(lambda: rpc(address, token, 'updates')['confirmed'], 'installed startup confirmation')
                if not new_feed.exists(): shutil.copytree(release, new_feed)
                offered = engine(cli, 'check', codes=(100,))
                assert offered['latest_version'] == new_version, offered
                passed(('portable' if portable else 'installed') + ' engine discovers the GitHub-mode update')
                if windows and not portable:
                    from cyinstaller_acceptance import close_windows, updater_windows
                    wait(lambda: not rpc(address, token, 'updates')['busy'], 'startup confirmation finishes')
                    rpc(address, token, 'updates', action='open')
                    ui_pid = wait(lambda: updater_windows(process.pid), 'updater window')[0]
                    assert rpc(address, token, 'status') is not None
                    close_windows(ui_pid)
                    wait(lambda: ui_pid not in updater_windows(process.pid), 'Later closes updater')
                    assert process.poll() is None and json.loads(receipt.read_text(encoding='utf-8'))['version'] == old_version
                    passed('Later leaves the application usable and the installed version unchanged')
                asset = 'portable_payload' if portable else 'payload'
                metadata = json.loads((new_feed / 'update.json').read_text(encoding='utf-8'))
                payload = new_feed / metadata['assets'][platform][asset]['file']
                original_payload = payload.read_bytes()
                try:
                    with payload.open('ab') as handle: handle.write(b'altered')
                    engine(cli, 'update', '--download-only', codes=(4,))
                finally: payload.write_bytes(original_payload)
                assert all(sha(p) == value for p, value in saved.items())
                passed(('portable' if portable else 'installed') + ' rejects an altered payload and preserves user data')
                engine(cli, 'update', '--download-only', codes=(102,))
                if not portable:
                    project = home / 'Documents/CyDAW/Update acceptance.cydaw'
                    project.parent.mkdir(parents=True, exist_ok=True)
                    rpc(address, token, 'add_midi_track', name='Release acceptance unsaved work')
                    if windows:
                        close_windows(process.pid)
                        time.sleep(.8)
                        assert process.poll() is None
                        engine(cli, 'update', '--apply', codes=(7,))
                        assert process.poll() is None and json.loads(receipt.read_text(encoding='utf-8'))['version'] == old_version
                        passed('normal update closure waits for unsaved work instead of discarding it')
                    rpc(address, token, 'save_project', path=str(project))
                    assert project.is_file()
                    saved[project] = sha(project)
                    installed_saved = dict(saved)
                new_address = port()
                arguments = ['--silent', '--hidden', '--control-port=' + str(new_address)]
                relaunch = subprocess.list2cmdline(arguments) if windows else shlex.join(arguments)
                update_env = dict(env)
                if portable:
                    update_env.pop('CYDAW_NO_RECOVERY', None)
                # A relaunched application may inherit the updater's output handles.
                # Wait for the updater itself, without waiting for inherited pipe EOF.
                log = output / ('portable-update.log' if portable else 'installed-update.log')
                with log.open('wb') as stream:
                    updating = subprocess.Popen([str(cli), '--json', 'update', '--apply', '--wait-pid', str(process.pid),
                        '--relaunch', '--relaunch-args', relaunch], env=update_env, stdout=stream, stderr=stream)
                    rpc(address, token, 'quit')
                    assert process.wait(timeout=30) == 0
                    assert updating.wait(timeout=900) == 0, log.read_text(encoding='utf-8', errors='replace')[-6000:]
                active_port = new_address
                state = wait(lambda: rpc(new_address, token, 'updates').get('confirmed') and rpc(new_address, token, 'updates'),
                    'updated application startup confirmation')
                assert state['applicationVersion'] == new_version and state['updatedFrom'] == old_version, state
                if portable: assert state['portable'] and state['managed'], state
                assert all(sha(p) == value for p, value in saved.items())
                passed(('portable' if portable else 'installed') + ' applies, normally closes, relaunches and confirms the real new application')
                if portable:
                    custom = current / 'UserData/cache/Custom é'
                    custom.mkdir(parents=True, exist_ok=True)
                    locations = rpc(new_address, token, 'locations', set='cache', folder=str(custom), take=False)
                    settings = Path(locations['settings'])
                    assert settings.resolve().is_relative_to(current)
                    assert json.loads(settings.read_text(encoding='utf-8'))['folders']['cache'] == 'portable:UserData/cache/Custom é'
                rpc(new_address, token, 'quit')
                wait(lambda: not can_connect(new_address), 'updated app closes')
                wait(lambda: not running(app), 'updated application process exits')
                active_port = None
                engine(cli, 'verify')
                if portable:
                    assert all(sha(other / name) == value for name, value in other_bytes.items())
                    assert all(sha(installed / name) == value for name, value in installed_bytes.items())
                    moved = work / 'Portable moved again'
                    assert current.is_relative_to(work) and moved.is_relative_to(work)
                    current.rename(moved)
                    saved = {moved / p.relative_to(current): value for p, value in saved.items()}
                    cli = moved / '_cyinstall' / engine_name
                    moved_address = port()
                    moved_app = moved / exe_name
                    moved_process = subprocess.Popen([str(moved_app), '--silent', '--hidden', '--control-port=' + str(moved_address)],
                        env=update_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    try:
                        moved_locations = wait(lambda: rpc(moved_address, token, 'locations'), 'moved portable locations')
                        cache = next(item for item in moved_locations['locations'] if item['key'] == 'cache')
                        assert Path(cache['folder']) == moved / 'UserData/cache/Custom é', cache
                        rpc(moved_address, token, 'quit')
                        assert moved_process.wait(timeout=30) == 0
                    finally:
                        if moved_process.poll() is None:
                            moved_process.terminate(); moved_process.wait(timeout=10)
                    passed('portable custom locations survive a second folder move with Unicode paths')
                    engine(cli, 'rollback')
                    assert json.loads((moved / '_cyinstall/app-install.json').read_text())['version'] == old_version
                    assert all(sha(p) == value for p, value in saved.items())
                    passed('portable rollback works after two moves; user data, other portable and installed copy remain intact')
            finally:
                if active_port:
                    try: rpc(active_port, token, 'quit')
                    except (OSError, AssertionError): pass
                for pid in running(app):
                    try: os.kill(pid, signal.SIGTERM)
                    except OSError: pass
                if process.poll() is None:
                    process.terminate(); process.wait(timeout=10)
        engine(installed_cli, 'uninstall', '--clean', '--keep', 'config,data', '--yes')
        assert all(sha(p) == value for p, value in installed_saved.items())
        passed('sandbox installation uninstalls while keeping declared user data')
        if args.signed_baseline:
            legacy = work / 'legacy-signed'
            signed_setup = next(args.signed_baseline.resolve().glob('*-setup.exe' if windows else '*-setup.run'))
            setup(signed_setup, legacy)
            legacy_cli = legacy / '_cyinstall' / engine_name
            legacy_receipt = legacy / '_cyinstall/app-install.json'
            original_receipt = sha(legacy_receipt)
            declared = json.loads(legacy_receipt.read_text(encoding='utf-8'))['paths']
            kept = Path(declared['config']) / 'signed-migration.ini'
            assert kept.resolve().is_relative_to(work)
            kept.parent.mkdir(parents=True, exist_ok=True);kept.write_text('preserve signed tester configuration')
            for arguments in (('check',), ('update', '--download-only')):
                rejected = engine(legacy_cli, *arguments, codes=(4, 5))
                # The historical engine reports a missing mandatory signature as
                # NETWORK_ERROR (5). It must never retry in unsigned GitHub mode.
                assert rejected['code'] == 4 or 'update.json.sig' in rejected.get('message', ''), rejected
            assert sha(legacy_receipt) == original_receipt
            new_setup = release / ('CyDaw-' + new_version + '-' + platform + '-setup' + ('.exe' if windows else '.run'))
            setup(new_setup, legacy, codes=(18,))
            assert sha(legacy_receipt) == original_receipt
            passed('signed local installation refuses an ordinary unsigned update and receipt replacement')
            engine(legacy_cli, 'uninstall', '--clean', '--keep', 'config,data', '--yes')
            # Uninstall may retain unowned files in the previous directory.
            # The documented migration establishes trust in a fresh empty root.
            migrated = work / 'migrated-github'
            setup(new_setup, migrated)
            engine(migrated / '_cyinstall' / engine_name, 'verify')
            assert kept.read_text() == 'preserve signed tester configuration'
            engine(migrated / '_cyinstall' / engine_name, 'uninstall', '--clean', '--keep', 'config,data', '--yes')
            passed('explicit fresh-install migration from local signed tests preserves user configuration')
    (output / 'checks.json').write_text(json.dumps(dict(platform=platform, baseline=old_version,
        version=new_version, checks=checks, complete=True), indent=2) + '\n', encoding='utf-8')
    print(str(len(checks)) + ' native release acceptance checks passed', flush=True)


def can_connect(address):
    try:
        with socket.create_connection(('127.0.0.1', address), timeout=.3): return True
    except OSError:
        return False


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('baseline', 'release', 'output'): parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--signed-baseline', type=Path)
    run(parser.parse_args())
