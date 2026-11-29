"""Exercise the actual native CyDaw Linux setup in an isolated CyInstaller sandbox."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import signal
import socket
import subprocess
import tempfile
import time

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--setup',type=Path,required=True);p.add_argument('--output',type=Path,required=True);p.add_argument('--gui',action='store_true');a=p.parse_args()
    out=a.output.resolve();out.mkdir(parents=True,exist_ok=True);checks=[]
    def passed(name):
        checks.append(name);print('PASS',name,flush=True)
        (out/'installer-results.json').write_text(json.dumps({'checks':checks,'setupSha256':hashlib.sha256(a.setup.read_bytes()).hexdigest()},indent=2)+'\n')
    with tempfile.TemporaryDirectory(prefix='cydaw-installer-linux-') as temporary:
        root=Path(temporary);sandbox=root/'sandbox';home=sandbox/'home';home.mkdir(parents=True)
        releases=root/'releases';shutil.copytree(a.setup.resolve().parent,releases/'MrMybal/CyDaw/v0.79.1')
        env=dict(os.environ,CYI_SANDBOX=str(sandbox),CYI_RELEASES_DIR=str(releases),HOME=str(home),USERPROFILE=str(home),
            XDG_CONFIG_HOME=str(home/'.config'),XDG_DATA_HOME=str(home/'.local/share'),
            XDG_CACHE_HOME=str(home/'.cache'),XDG_STATE_HOME=str(home/'.local/state'),
            CYDAW_NO_RECOVERY='1',CYDAW_TEST_VIRTUAL_AUDIO='1',CYDAW_SINGLE_VIEWPORT='1')
        def run(exe,*arguments,codes=(0,)):
            result=subprocess.run([str(exe),*map(str,arguments)],env=env,capture_output=True,text=True,timeout=180)
            assert result.returncode in codes,(arguments,result.returncode,result.stdout[-5000:],result.stderr[-5000:])
            return result
        def engine(*arguments,codes=(0,)):
            result=run(cli,'--json',*arguments,codes=codes)
            events=[json.loads(line) for line in result.stdout.splitlines() if line.startswith('{')]
            final=[e for e in events if e.get('type')=='result'][-1]
            assert final['code']==result.returncode,final
            return final
        install=home/'.local/opt/CyDaw';cli=install/'_cyinstall/cyinstall';ui=cli.with_name('cyinstall-ui')
        config=home/'.config/CyDAW/Assistant/mcp-settings.json';config.parent.mkdir(parents=True)
        config.write_text('{"profile":"free","qaPreserve":true}')
        bank=home/'.local/share/CyDAW/Banks/personal.dat';bank.parent.mkdir(parents=True);bank.write_bytes(b'personal library')
        project=home/'Documents/CyDAW/Personal.cydaw';project.parent.mkdir(parents=True);project.write_bytes(b'personal document')
        occupied=home/'.local/opt/occupied';occupied.mkdir(parents=True);(occupied/'keep').write_text('keep')
        rejected=run(a.setup,'--silent','--dir',occupied,codes=(2,))
        assert 'not expected' not in rejected.stderr,(rejected.stdout,rejected.stderr)
        assert (occupied/'keep').read_text()=='keep';passed('occupied directory refused without changing its files')
        run(a.setup,'--silent','--dir',install,'--set','associate_files=false')
        assert all(os.access(f,os.X_OK) for f in (cli,ui,install/'CyDaw',install/'cydawctl',install/'CyDAWPluginWorker'))
        assert (install/'Factory/catalogue.json').is_file() and (install/'Factory/banks.json').is_file()
        passed('offline setup installed native application, CLI, worker and matching installer engines')
        assert engine('verify')['code']==0;passed('installed payload hashes verified by CyInstaller')
        token=secrets.token_hex(32);env['CYDAW_CONTROL_TOKEN']=token
        with socket.socket() as s:s.bind(('127.0.0.1',0));port=s.getsockname()[1]
        def query(command,**arguments):
            with socket.create_connection(('127.0.0.1',port),timeout=3) as s:
                s.settimeout(20);s.sendall((json.dumps(dict(cmd=command,token=token,**arguments))+'\n').encode())
                result=json.loads(s.makefile('rb').readline())
            assert result['ok'],result
            return result.get('result')
        def wait(fn,timeout=40):
            deadline=time.monotonic()+timeout
            while time.monotonic()<deadline:
                try:
                    if result:=fn():return result
                except (OSError,ValueError):pass
                time.sleep(.1)
            raise AssertionError('Timed out waiting for installed application')
        with (out/'installed-app.log').open('w') as log:
            app=subprocess.Popen([install/'CyDaw','--silent',f'--control-port={port}'],env=env,stdout=log,stderr=log)
            def relays():
                found=[]
                for proc in Path('/proc').iterdir():
                    try:
                        args=(proc/'cmdline').read_bytes().split(b'\0')
                        if b'--wait-pid' in args and str(app.pid).encode() in args and (args[0]==str(ui).encode() or b'mrmybal.cydaw' in args):found.append(int(proc.name))
                    except (OSError,ValueError):pass
                return found
            try:
                wait(lambda:query('updates').get('confirmed'))
                passed('installed application launches and confirms startup with its installed engine')
                query('snapshot',path=str(out/'installed-linux.png'));wait(lambda:(out/'installed-linux.png').is_file())
                query('set_tempo',bpm=128)
                os.kill(app.pid,signal.SIGTERM);time.sleep(.5)
                assert app.poll() is None,'SIGTERM discarded an unsaved session'
                query('snapshot',path=str(out/'unsaved-close-linux.png'));wait(lambda:(out/'unsaved-close-linux.png').is_file())
                passed('SIGTERM requests normal close and preserves an unsaved session')
                query('save_project',path=str(root/'Saved.cydaw'))
                passed('installed application accepts real session changes and renders its OpenGL interface')
                wait(lambda:query('samples_status')['loaded'],timeout=120)
                assert query('factory_instruments')['instruments'],'Factory catalogue was not loaded'
                wait(lambda:not query('updates')['busy'])
                query('updates',action='open');time.sleep(1)
                assert app.poll() is None;passed('opening updater preserves the running application')
                assert wait(relays),'No installer relay'
                assert query('updates')['busy'],'Updater no longer tracked'
                os.kill(app.pid,signal.SIGTERM);assert app.wait(timeout=20)==0
                assert relays(),'Installer relay exited with application'
                passed('application closes normally while installer relay survives')
            finally:
                if app.poll() is None:
                    app.terminate()
                    try:app.wait(timeout=5)
                    except subprocess.TimeoutExpired:app.kill();app.wait(timeout=5)
                # Only relay processes launched for this exact temporary app PID.
                for pid in relays():
                    try:os.kill(pid,15)
                    except OSError:pass
        run(a.setup,'--silent',codes=(18,));passed('repeated setup recognizes the managed installation')
        engine('uninstall','--clean','--keep','config,data','--yes')
        assert not (install/'CyDaw').exists();passed('installed program uninstalled cleanly')
        assert json.loads(config.read_text())['qaPreserve'] and bank.read_bytes()==b'personal library' and project.read_bytes()==b'personal document'
        passed('uninstall preserves user configuration, libraries and projects')
        if a.gui:
            captures=out/'setup-ui'
            run(a.setup,'--dir',install,'--set','associate_files=false','--capture-dir',captures)
            assert (install/'CyDaw').is_file() and len(list(captures.glob('*.png')))>=3
            engine('verify');passed('graphical setup completes its real pages and installs a verified payload')
            uninstall_captures=out/'uninstall-ui'
            run(ui,'maintenance','--capture-dir',uninstall_captures,'--choice','uninstall')
            assert not (install/'CyDaw').exists() and list(uninstall_captures.glob('*.png'))
            passed('graphical maintenance uninstalls and produces page captures')
    print(f'{len(checks)} Linux installer checks passed')

if __name__=='__main__':main()
