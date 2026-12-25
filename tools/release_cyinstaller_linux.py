"""Create the separate native Ubuntu 24.04 x64 CyInstaller release locally."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile
from release_common import verified_engine, release_environment, verify_release

ROOT=Path(__file__).resolve().parents[1]

def release(engine, build, output, engine_archive, engine_source, previous=None):
    if os.name!='posix':raise RuntimeError('Run this script on Linux with a native Linux CyInstaller engine')
    engine,build,output,engine_source=(Path(p).resolve() for p in (engine,build,output,engine_source))
    verified_engine(engine, engine_archive, 'linux-x64')
    if output.exists() and any(output.iterdir()):raise ValueError('Use an empty release output directory: '+str(output))
    for file in (engine,engine.with_name('cyinstall-ui'),build/'CyDaw',build/'cydawctl',build/'CyDAWPluginWorker'):
        if not file.is_file() or not os.access(file,os.X_OK):raise ValueError('Missing executable: '+str(file))
    manifest=ROOT/'.cyinstaller/cyinstaller.linux.json'
    subprocess.run([engine,'manifest','validate',manifest],check=True)
    spec=importlib.util.spec_from_file_location('validate_help',ROOT/'.CyDocBuild/tools/validate.py')
    validator=importlib.util.module_from_spec(spec);spec.loader.exec_module(validator);validator.validate(build/'Documentation')
    import re
    version=re.search(r'project\(CyDAW VERSION ([0-9.]+)',(ROOT/'CMakeLists.txt').read_text())[1]
    with tempfile.TemporaryDirectory(prefix='cydaw-linux-release-') as temporary:
        payload=Path(temporary)/'payload';payload.mkdir()
        dependencies={}
        for name in ('CyDaw','cydawctl','CyDAWPluginWorker'):
            binary=build/name
            linked=subprocess.check_output(['ldd',binary],text=True,stderr=subprocess.STDOUT)
            if 'not found' in linked:raise RuntimeError('Unresolved runtime dependencies: '+linked)
            dependencies[name]=linked
            shutil.copy2(binary,payload/name)
        if not (build/'AssistantGuide.md').is_file():raise ValueError('Missing assistant documentation resource')
        shutil.copy2(build/'AssistantGuide.md',payload/'AssistantGuide.md')
        for name in ('fonts','i18n','tools','Licenses','JSFX','Documentation','ControlPlugins'):
            if (build/name).is_dir():shutil.copytree(build/name,payload/name,ignore=shutil.ignore_patterns('__pycache__','*.pyc'))
        shutil.copytree(ROOT/'content/controllers',payload/'Controllers')
        factory=ROOT/'content/factory'
        if not (factory/'catalogue.json').is_file():raise ValueError('Missing factory catalogue')
        shutil.copytree(factory,payload/'Factory',ignore=shutil.ignore_patterns('*.flac','*.wav','Sound Models'))
        (payload/'templates').mkdir()
        for name in ('LICENSE','README.md','README.fr.md','VERSION.md','VERSION.fr.md'):
            shutil.copy2(ROOT/name,payload/name)
        for name in ('imgui','zstd'):
            destination=payload/'Licenses'/name;destination.mkdir(exist_ok=True)
            for license in (ROOT/'third_party'/name).glob('LICENSE*'):shutil.copy2(license,destination/license.name)
        for license in (ROOT/'third_party/imgui/misc/fonts').glob('*.txt'):shutil.copy2(license,payload/'fonts'/license.name)
        notices=payload/'Licenses/CyInstaller';notices.mkdir(parents=True,exist_ok=True)
        if not (engine_source/'LICENSE').is_file():raise ValueError('CyInstaller source notices are required')
        shutil.copy2(engine_source/'LICENSE',notices/'LICENSE')
        shutil.copytree(engine_source/'licenses',notices/'dependencies')
        shutil.copy2(ROOT/'resources/branding/cydaw-logo-512.png',payload/'cydaw.png')
        shutil.copy2(ROOT/'docs/LINUX_VALIDATION.fr.md',payload/'LISEZ-MOI-LINUX.md')
        shutil.copy2(ROOT/'docs/LINUX_VALIDATION.md',payload/'README-LINUX.md')
        (payload/'Runtime-dependencies.json').write_text(json.dumps({'target':'Ubuntu 24.04 x64','libraries':'system-provided, not bundled','ldd':dependencies},indent=2)+'\n')
        (notices/'ENGINE-SHA256.json').write_text(json.dumps({f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in (engine,engine.with_name('cyinstall-ui'))},indent=2)+'\n')
        arguments=[engine,'--json','release','--manifest',manifest,'--changelog',ROOT/'CHANGELOG.md','--app-dir',payload,'--version',version,'--platform','linux-x64','--out',output]
        if previous:arguments+=['--previous',Path(previous).resolve()]
        subprocess.run(arguments,check=True,env=release_environment())
    for line in (output/'SHA256SUMS.txt').read_text().splitlines():
        expected,name=line.split('  ',1)
        if hashlib.sha256((output/name).read_bytes()).hexdigest()!=expected:raise ValueError('Checksum mismatch: '+name)
    with zipfile.ZipFile(output/f'CyDaw-{version}-linux-x64.zip') as archive:
        if archive.testzip() is not None or not {'CyDaw','cydawctl','CyDAWPluginWorker'}<=set(archive.namelist()):raise ValueError('Incomplete Linux payload')
        if any(n.startswith('_cyinstall/') for n in archive.namelist()):raise ValueError('Installer-owned payload content')
    print(json.dumps(verify_release(output,version,'linux-x64')))

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for name in ('engine','build-dir','output','engine-archive','engine-source'):p.add_argument('--'+name,type=Path,required=True)
    p.add_argument('--previous',type=Path)
    a=p.parse_args();release(a.engine,a.build_dir,a.output,a.engine_archive,a.engine_source,a.previous)
