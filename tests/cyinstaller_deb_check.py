"""Test actual local Debian installation/update on a disposable WSL target.

Refuses an existing CyDaw package or application directory. Does not add APT
repositories, and removes only the test package it installed.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from cyinstaller_release_check import port, rpc, wait, running


def main(args):
    assert os.name == 'posix' and os.geteuid() == 0, 'Requires the isolated WSL root target'
    status = subprocess.run(['dpkg-query', '-W', '-f=${Status}', 'cydaw'], capture_output=True, text=True)
    assert 'install ok installed' not in status.stdout, 'An existing package must not be replaced'
    install = Path('/opt/mrmybal.cydaw')
    assert not install.exists(), 'An existing installation must not be touched'
    sources = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in Path('/etc/apt').rglob('*')
               if p.is_file() and p.suffix in ('.list', '.sources')}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    checks = []
    def passed(label):
        checks.append(label);print('PASS', label, flush=True)
        args.output.write_text(json.dumps(dict(version='0.79.2', phase='github_update' if args.online else 'local_package', checks=checks), indent=2)+'\n')
    with tempfile.TemporaryDirectory(prefix='cydaw-deb-acceptance-') as temporary:
        work = Path(temporary);home = work/'home';home.mkdir()
        feed = work/'feed';latest = feed/'MrMybal/CyDaw/v0.79.2'
        shutil.copytree(args.release.resolve(), latest)
        env = dict(os.environ, HOME=str(home), USERPROFILE=str(home),
                   XDG_CONFIG_HOME=str(home/'.config'), XDG_DATA_HOME=str(home/'.local/share'),
                   XDG_CACHE_HOME=str(home/'.cache'), XDG_STATE_HOME=str(home/'.local/state'),
                   CYI_RELEASES_DIR=str(feed), CYDAW_CONTROL_TOKEN='deb-local-acceptance',
                   CYDAW_NO_RECOVERY='1', CYDAW_TEST_VIRTUAL_AUDIO='1', CYDAW_SINGLE_VIEWPORT='1',
                   DEBIAN_FRONTEND='noninteractive')
        env.pop('CYI_SANDBOX', None)
        apt_config = work/'apt.conf'
        apt_config.write_text('DPkg::Lock::Timeout "900";\n')
        env['APT_CONFIG'] = str(apt_config)
        def run(command, codes=(0,)):
            # Once dpkg starts, do not kill it at a test deadline. APT itself
            # bounds the wait for another package manager's lock.
            package_transaction = str(command[0]) == 'apt-get' or '--apply' in command
            result = subprocess.run(list(map(str, command)), env=env, capture_output=True, text=True,
                timeout=None if package_transaction else 900)
            assert result.returncode in codes, (command, result.returncode, result.stdout[-4000:], result.stderr[-4000:])
            return result
        cli = install/'_cyinstall/cyinstall';app = install/'CyDaw'
        def engine(*arguments, codes=(0,)):return run([cli, '--json', *arguments], codes)
        try:
            baseline = next(args.baseline.resolve().glob('*.deb'))
            run(['apt-get','-y','--no-remove','--no-install-recommends','install',baseline])
            old_version = '0.79.2' if args.same_version else '0.79.1'
            assert subprocess.check_output(['dpkg-query','-W','-f=${Version}','cydaw'],text=True)==old_version
            engine('verify');passed('actual baseline Debian package installs and verifies under /opt')
            personal = home/'.config/CyDAW/personal.ini';personal.parent.mkdir(parents=True);personal.write_text('keep Debian user settings')
            if args.online:
                # Native Debian operations intentionally ignore the sandbox feed.
                # Exercise this path against GitHub after the real release exists.
                env.pop('CYI_RELEASES_DIR', None)
                engine('check', codes=(0,) if args.same_version else (100,))
                if args.same_version:
                    engine('repair', '--full')
                    passed('native Debian engine checks and reinstalls the same version from the actual HTTPS GitHub release')
                else:
                    engine('update','--download-only',codes=(102,))
                    passed('native Debian engine discovers and downloads the actual HTTPS GitHub release')
                    engine('update','--apply')
            else:
                metadata=json.loads((latest/'update.json').read_text())
                asset=next(a for a in metadata['assets']['linux-x64'].values() if a['file'].endswith('.deb'))
                package=latest/asset['file']
                assert package.stat().st_size==asset['size'] and hashlib.sha256(package.read_bytes()).hexdigest()==asset['sha256']
                passed('actual local Debian package matches the release metadata size and SHA-256')
                command = ['apt-get','-y','--no-remove','--no-install-recommends']
                if args.same_version: command.append('--reinstall')
                run(command + ['install',package])
            assert subprocess.check_output(['dpkg-query','-W','-f=${Version}','cydaw'],text=True)=='0.79.2'
            engine('verify');passed('verified local .deb installs through APT and registers version 0.79.2')
            address=port()
            process=subprocess.Popen([app,'--silent','--hidden','--cy-updated-from='+old_version,'--control-port='+str(address)],env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            try:
                state=wait(lambda:rpc(address,env['CYDAW_CONTROL_TOKEN'],'updates').get('confirmed') and rpc(address,env['CYDAW_CONTROL_TOKEN'],'updates'), 'Debian startup confirmation')
                assert state['applicationVersion']=='0.79.2' and state['managed'],state
                rpc(address,env['CYDAW_CONTROL_TOKEN'],'quit');assert process.wait(timeout=30)==0
            finally:
                if process.poll() is None:process.terminate();process.wait(timeout=10)
            assert personal.read_text()=='keep Debian user settings'
            passed('Debian application starts, confirms and closes normally with user settings preserved')
        finally:
            if (install/'_cyinstall/app-install.json').exists():
                for pid in running(app):
                    try:os.kill(pid,15)
                    except OSError:pass
            if install.exists():
                receipt = json.loads((install/'_cyinstall/app-install.json').read_text())
                assert receipt['app_id'] == 'mrmybal.cydaw' and receipt['version'] in ('0.79.1','0.79.2'), receipt
                run(['apt-get','-y','remove','cydaw'])
        assert not app.exists() and personal.read_text()=='keep Debian user settings'
        assert all(Path(name).is_file() and hashlib.sha256(Path(name).read_bytes()).hexdigest()==digest for name,digest in sources.items())
        assert set(sources)=={str(p) for p in Path('/etc/apt').rglob('*') if p.is_file() and p.suffix in ('.list','.sources')}
        passed('removal preserves user data and all original APT source files remain unchanged')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for name in ('baseline','release','output'):p.add_argument('--'+name,type=Path,required=True)
    p.add_argument('--online',action='store_true',help='Test the actual GitHub engine update after publication')
    p.add_argument('--same-version',action='store_true',help='Validate replacement packaging at the unchanged application version')
    main(p.parse_args())
