"""CyDaw/CyModelHub acceptance using a private service and synthetic CLAP files only."""
import argparse
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--probe', type=Path, required=True)
    parser.add_argument('--service', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve(); out.mkdir(parents=True, exist_ok=True)
    cases = []
    def passed(name):
        cases.append(name); print('PASS:', name, flush=True)
    with tempfile.TemporaryDirectory(prefix='cydaw-modelhub-') as temporary:
        root = Path(temporary)
        # Copy the executable so the test never locks a shared developer build,
        # with the folders it reads at start (documentation, locales…).
        service = root/'bin/CyModelHubService.exe'; service.parent.mkdir()
        shutil.copy2(args.service, service)
        for resources in args.service.resolve().parent.iterdir():
            if resources.is_dir():
                shutil.copytree(resources, service.parent/resources.name)
        # Use the exact built application with a tiny private Factory catalogue.
        # The production catalogue's large sampler maps are unrelated to this test.
        app_exe = root/'app/CyDAW 2.exe'; app_exe.parent.mkdir()
        shutil.copy2(args.exe, app_exe)
        for dll in args.exe.resolve().parent.glob('*.dll'):
            shutil.copy2(dll, app_exe.parent/dll.name)
        factory=app_exe.parent/'Factory';factory.mkdir()
        (factory/'catalogue.json').write_text('{"instruments":[]}',encoding='utf-8')
        env = dict(os.environ, CYMODELHUB_DATA=str(root/'hub'), CYMODELHUB_SERVICE=str(service),
                   APPDATA=str(root/'Roaming'), LOCALAPPDATA=str(root/'Local'), USERPROFILE=str(root/'home'),
                   HOME=str(root/'home'), HF_HOME=str(root/'hf'), HF_HUB_CACHE=str(root/'hf/hub'),
                   OLLAMA_MODELS=str(root/'ollama'), LM_STUDIO_MODELS=str(root/'lmstudio'), HF_TOKEN='',
                   CYDAW_NO_RECOVERY='1', CYDAW_TEST_VIRTUAL_AUDIO='1', CYDAW_CONTROL_TOKEN='',
                   CYDAW_SINGLE_VIEWPORT='1')
        env['CYDAW_COMPANION_PYTHON'] = sys.executable
        env['XDG_CONFIG_HOME']=env['APPDATA'];env['XDG_DATA_HOME']=env['LOCALAPPDATA']
        for key in ('APPDATA','LOCALAPPDATA','USERPROFILE','HF_HUB_CACHE','OLLAMA_MODELS','LM_STUDIO_MODELS'):
            Path(env[key]).mkdir(parents=True, exist_ok=True)
        files = {'config.json': b'{"model_type":"clap","architectures":["ClapModel"],"projection_dim":512}',
                 'pytorch_model.bin': b'Synthetic CLAP fixture. Never pass these fake weights to a real engine.'}
        shared = root/'shared models/fixture'; shared.mkdir(parents=True)
        for name, data in files.items(): (shared/name).write_bytes(data)
        contract = dict(name='fixture', revision='fixture-v1', files=[dict(path=name, size=len(data),
            sha256=hashlib.sha256(data).hexdigest()) for name,data in files.items()])
        spec = root/'contract.json'; spec.write_text(json.dumps(contract), encoding='utf-8')
        catalogue = root/'models.json'
        model = dict(id='fixture', version='1', title='CyDaw fixture CLAP', kind='clap', provider='local test',
            default=True, validated=False, licence=dict(name='Test only', requiresAcceptance=False),
            source=dict(host='127.0.0.1', revision=contract['revision'], baseUrl='http://127.0.0.1/unused/'),
            files=contract['files'], dimension=512)
        catalogue.write_text(json.dumps(dict(format='cydaw-ai-models', version=1, models=[model])), encoding='utf-8')
        locations = root/'locations.json'
        locations.write_text(json.dumps(dict(format='CyDAW Locations', version=1,
            folders={k:str(root/k) for k in ('cache','aiModels','companion','banks','devices','presets','mixes','foundry','pluginExports')})), encoding='utf-8')
        env.update(CYDAW_MODELS_CATALOGUE=str(catalogue), CYDAW_LOCATIONS_FILE=str(locations),
                   CYDAW_DJ_COLLECTION_FILE=str(root/'dj.json'))
        def probe(operation, *extra, environment=None):
            result = subprocess.run([str(args.probe.resolve()), str(service), str(spec), operation, *map(str,extra)],
                env=environment or env, capture_output=True, text=True, encoding='utf-8', timeout=45)
            assert result.returncode == 0, result.stderr
            return json.loads(result.stdout)
        def wait(fn, timeout=30):
            end = time.monotonic()+timeout
            while time.monotonic()<end:
                try:
                    value=fn()
                    if value: return value
                except (OSError, ValueError): pass
                time.sleep(.05)
            raise AssertionError('condition timed out')
        def descriptor(): return json.loads((root/'hub/service.json').read_text(encoding='utf-8'))
        app = None
        try:
            assert probe('list')['total'] == 0
            desc=descriptor()
            assert desc['pid'] and urllib.request.urlopen(desc['url']+'/health', timeout=3).status == 200
            passed('C++ client starts and connects to the isolated local service')
            assert probe('check')['status'] == 'absent'
            assert not probe('resolve', 'missing-fixture')['found']
            passed('strict absent model and missing user selection')
            result=probe('register', shared)
            assert result['status']=='ready' and Path(result['entry'])==shared
            assert probe('resolve','fixture')['found']
            assert Path(probe('check')['entry'])==shared
            passed('fictional CLAP registered, resolved and checked at the original shared path')

            with socket.socket() as listener:
                listener.bind(('127.0.0.1',0)); port=listener.getsockname()[1]
            def q(**request):
                with socket.create_connection(('127.0.0.1',port), timeout=3) as sock:
                    sock.settimeout(10);sock.sendall((json.dumps(request)+'\n').encode())
                    reply=json.loads(sock.makefile('rb').readline())
                assert reply.get('ok'), reply
                return reply['result']
            def launch(environment):
                return subprocess.Popen([str(app_exe),'--hidden','--silent',f'--control-port={port}',
                    '--window-size=1600x1000','--language=en'],env=environment,cwd=root,
                    stdout=(out/'application.log').open('a',encoding='utf-8'),stderr=subprocess.STDOUT)
            app=launch(env); wait(lambda:q(cmd='status'))
            # ai_models also starts the existing sample-library catalogue job.
            # Let that independent factory-map read finish before checking close.
            before=time.monotonic(); q(cmd='ai_models',refreshHub=True)
            assert time.monotonic()-before<2, 'Hub request blocked the interface'
            result=wait(lambda:(r if not r['install']['running'] else None) if (r:=q(cmd='ai_models')) else None)
            assert result['hub']['connected'] and result['hub']['total']>=1, result
            fixture=next(m for m in result['models'] if m['id']=='fixture')
            assert fixture['installed'] and fixture['shared'] and fixture['folder']=='', fixture
            passed('application lists the shared catalogue asynchronously and activates compatible CLAP')
            q(cmd='ai_models', selectShared='fixture')
            result=wait(lambda:(r if not r['install']['running'] else None) if (r:=q(cmd='ai_models')) else None)
            assert not result['install']['error'], result
            assert next(m for m in result['models'] if m['id']=='fixture')['shared']
            q(cmd='show_dialog', name='semantic')
            time.sleep(.5)
            q(cmd='snapshot',path=str(out/'shared-catalogue.png'))
            # A remote remove must not mutate a shared model either.
            with socket.create_connection(('127.0.0.1',port), timeout=3) as sock:
                sock.sendall((json.dumps(dict(cmd='ai_models',remove='fixture'))+'\n').encode())
                assert not json.loads(sock.makefile('rb').readline())['ok']
            assert all((shared/name).read_bytes()==data for name,data in files.items())
            assert not (root/'aiModels/fixture/1/pytorch_model.bin').exists()
            passed('user selection reuses shared files; no private copy, mutation or removal')
            q(cmd='ai_models',selectShared='missing-fixture')
            result=wait(lambda:(r if not r['install']['running'] else None) if (r:=q(cmd='ai_models')) else None)
            assert 'absent' in result['install']['error'].lower(),result
            passed('application reports an absent selected model')
            wait(lambda:q(cmd='samples_status')['loaded'], timeout=120)
            q(cmd='quit'); assert app.wait(timeout=20)==0; app=None
            assert urllib.request.urlopen(desc['url']+'/health',timeout=3).status==200
            passed('service remains active after application closes')

            # Delegation: a new identity is downloaded from a local fixture source.
            remote=root/'remote';remote.mkdir()
            for name,data in files.items():(remote/name).write_bytes(data)
            hits={}; downloading=threading.Event()
            class Handler(SimpleHTTPRequestHandler):
                def __init__(self,*a,**kw):super().__init__(*a,directory=str(remote),**kw)
                def log_message(self,*a):pass
                def do_GET(self):
                    if self.headers.get('Range')=='bytes=0-0':
                        # Hub probes redirects/length before the actual transfer.
                        data=files[self.path.removeprefix('/')]
                        self.send_response(206)
                        self.send_header('Content-Range',f'bytes 0-0/{len(data)}')
                        self.send_header('Content-Length','1');self.end_headers()
                        self.wfile.write(data[:1]);return
                    hits[self.path]=hits.get(self.path,0)+1
                    if self.path.endswith('pytorch_model.bin'):
                        downloading.set();time.sleep(.5)
                    super().do_GET()
            with ThreadingHTTPServer(('127.0.0.1',0),Handler) as server:
                worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
                contract.update(name='fixture-install',revision='fixture-install-v1',baseUrl=f'http://127.0.0.1:{server.server_port}/')
                spec.write_text(json.dumps(contract),encoding='utf-8')
                results=[]; errors=[]
                def acquire():
                    try:results.append(probe('acquire'))
                    except Exception as error:errors.append(error)
                requester=threading.Thread(target=acquire);requester.start()
                assert downloading.wait(15)
                try:
                    again=probe('acquire');requester.join(timeout=45)
                finally:
                    server.shutdown();worker.join()
                assert not requester.is_alive() and not errors,(errors,results)
                installed=results[0]
                assert installed['status']=='ready' and again['entry']==installed['entry']
                assert Path(installed['entry']).is_relative_to(root/'hub/models')
                assert hits.get('/pytorch_model.bin')==1,hits
            passed('two clients join install/wait: one download and the same shared path')

            unavailable=dict(env,CYMODELHUB_DATA=str(root/'unavailable'),CYMODELHUB_SERVICE=str(root/'no-service.exe'))
            # The service argument also must be unavailable, so use a copied probe in a directory without a service.
            missing_probe=root/'probe/cydaw_modelhub_probe.exe';missing_probe.parent.mkdir();shutil.copy2(args.probe,missing_probe)
            missing=subprocess.run([str(missing_probe),str(root/'missing-service.exe'),str(spec),'check'],
                env=unavailable,capture_output=True,text=True,timeout=25)
            error=json.loads(missing.stdout)
            assert error['error']=='ServiceUnavailable' and 'releases/latest' in error['message'],error
            passed('client service unavailable error links the official setup')
            app=launch(unavailable);wait(lambda:q(cmd='status'))
            q(cmd='ai_models',refreshHub=True)
            result=wait(lambda:(r if not r['install']['running'] else None) if (r:=q(cmd='ai_models')) else None)
            assert result['hub']['code']=='ServiceUnavailable' and 'releases/latest' in result['hub']['error'],result
            q(cmd='show_dialog',name='semantic');time.sleep(.5)
            q(cmd='snapshot',path=str(out/'service-unavailable.png'))
            wait(lambda:q(cmd='samples_status')['loaded'], timeout=120)
            q(cmd='quit');assert app.wait(timeout=20)==0;app=None
            passed('application remains responsive and displays service unavailable with setup link')
        finally:
            if app is not None:
                app.terminate();app.wait(timeout=10)
            try:
                # This is exclusively the temporary service started by this test.
                data=descriptor()
                if data.get('pid'):
                    if os.name=='nt':
                        subprocess.run(['taskkill','/PID',str(data['pid']),'/T','/F'],
                            stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,timeout=15)
                    else:
                        import signal
                        os.kill(int(data['pid']),signal.SIGTERM)
                    time.sleep(.2)
            except (OSError,ValueError):pass
        (out/'results.json').write_text(json.dumps(dict(passed=cases,simulatedModels=True,simulatedAudio=True),indent=2)+'\n',encoding='utf-8')
    print(f'{len(cases)} CyDaw/CyModelHub checks passed')

if __name__=='__main__':main()
