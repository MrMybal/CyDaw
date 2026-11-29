"""Merge verified native platform releases using one identical application manifest."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import zipfile

from release_common import verify_release


def merge(inputs, output, extras=(), documentation=None):
    output = Path(output).resolve()
    if output.exists() and any(output.iterdir()):
        raise ValueError('Use an empty release directory')
    metadata = []
    manifest = None
    for platform, folder in inputs:
        folder = Path(folder).resolve()
        update = json.loads((folder / 'update.json').read_text(encoding='utf-8'))
        verify_release(folder, update['version'], platform)
        current = (folder / 'cyinstaller.json').read_bytes()
        if manifest is not None and current != manifest:
            raise ValueError('Both platforms must use the same application manifest bytes')
        manifest = current
        if metadata and any(update[key] != metadata[0][key] for key in ('version', 'app_id', 'manifest')):
            raise ValueError('Inconsistent application/version/manifest across platforms')
        metadata.append(update)
    output.mkdir(parents=True, exist_ok=True)
    for _, folder in inputs:
        for file in Path(folder).iterdir():
            if not file.is_file() or file.name in ('update.json', 'SHA256SUMS.txt'): continue
            destination = output / file.name
            if destination.exists():
                if destination.read_bytes() != file.read_bytes(): raise ValueError('Conflicting release asset: ' + file.name)
            else: shutil.copy2(file, destination)
    result = json.loads(json.dumps(metadata[0]))
    result['assets'] = {}
    for update in metadata:
        for platform, assets in update['assets'].items():
            if platform in result['assets']: raise ValueError('Duplicate platform: ' + platform)
            result['assets'][platform] = assets
    result['released_at'] = max(update['released_at'] for update in metadata)
    (output / 'update.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    for source in extras:
        source = Path(source)
        if (output / source.name).exists(): raise ValueError('Extra asset collides with a generated file')
        shutil.copy2(source, output / source.name)
    if documentation:
        source = Path(documentation).resolve()
        with zipfile.ZipFile(output / ('CyDaw-' + result['version'] + '-documentation.zip'), 'w', zipfile.ZIP_DEFLATED) as archive:
            for file in sorted(source.rglob('*')):
                if file.is_file(): archive.write(file, 'Documentation/' + file.relative_to(source).as_posix())
    sums = ''.join(hashlib.sha256(file.read_bytes()).hexdigest() + '  ' + file.name + '\n'
                   for file in sorted(output.iterdir()) if file.is_file() and file.name != 'SHA256SUMS.txt')
    (output / 'SHA256SUMS.txt').write_text(sums, encoding='utf-8')
    for platform, _ in inputs: verify_release(output, result['version'], platform)
    print(json.dumps(dict(version=result['version'], platforms=list(result['assets']), assets=len(list(output.iterdir())), output=str(output))))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--windows', type=Path, required=True)
    parser.add_argument('--linux', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--extra', type=Path, action='append', default=[])
    parser.add_argument('--documentation', type=Path)
    args = parser.parse_args()
    merge([('win-x64', args.windows), ('linux-x64', args.linux)], args.output, args.extra, args.documentation)
