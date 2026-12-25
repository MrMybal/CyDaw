"""Check the release payload without compiling audio/UI binaries."""
import importlib.util
from pathlib import Path
import tempfile
import shutil
import os
import json
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]

def module(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / ('tools/' + name + '.py'))
    value = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(value)
    return value

pack = module('package_v2_test')
publish = module('publish_v2_alpha')


class PackageTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        for name in ('CMakeLists.txt', 'LICENSE', 'README.md', 'README.fr.md', 'VERSION.md', 'VERSION.fr.md',
                     'docs/V2_TEST_BUILD.md',
                     'content/controllers/Profiles/mackie-control.json', 'content/controllers/Synths/midi-standard.json',
                     'content/factory/catalogue.json', 'build/CyDAW 2.exe', 'build/CyDAWPluginWorker.exe',
                     'build/fonts/Roboto-Medium.ttf', 'build/fonts/Cousine-Regular.ttf',
                     'build/i18n/en.json', 'build/Licenses/FFmpeg/LICENSE-LGPL-3.0.txt',
                     'build/Licenses/FFmpeg/sources/ffmpeg.tar.gz', 'build/ControlPlugins/Gamepads.cyctl',
                     'build/Licenses/nlohmann-json/LICENSE.MIT', 'build/Licenses/pugixml/LICENSE.md',
                     'build/Licenses/miniz/LICENSE', 'build/Licenses/stb/LICENSE',
                     'build/Licenses/CyAudioCore/LICENSE', 'build/Licenses/CyAudioCore/manifest.json',
                     'build/Licenses/CyDSP/LICENSE', 'build/Licenses/CyDSP/manifest.json',
                     'build/Licenses/CyUI/LICENSE', 'build/Licenses/CyUI/THIRD_PARTY_NOTICES.md',
                     'build/Licenses/CyUI/third_party/jetbrains-mono/OFL.txt',
                     'build/Licenses/CyModelHub/LICENSE-MIT',
                     'build/Licenses/CyModelHub/nlohmann-LICENSE.MIT',
                     'build/Licenses/CyUI/third_party/texteditor/LICENSE',
                     'build/Licenses/CyUI/third_party/lexilla/License.txt',
                     'build/Licenses/CyUI/third_party/scintilla/License.txt',
                     'build/Licenses/CyUI/third_party/SciTE-Properties-License.txt'):
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('project(CyDAW VERSION 0.79.0)' if name == 'CMakeLists.txt' else 'fixture', 'utf-8')
        for component in ('avcodec', 'avformat', 'avutil', 'swscale', 'swresample'):
            (self.root / 'build' / (component + '-1.dll')).write_bytes(b'fixture')
        candidates = [Path(os.environ['CYDAW_TEST_HELP_ROOT'])] if os.environ.get('CYDAW_TEST_HELP_ROOT') else [ROOT/'Documentation',ROOT/'build/cyui-migration/Documentation']
        source = next((p for p in candidates if (p/'DocData/integrity.json').is_file()), None)
        if source is None: raise RuntimeError('Generate CyDoc help first: python .CyDocBuild/tools/build.py')
        shutil.copytree(source, self.root/'build/Documentation')
        self.patch = patch.object(pack, 'ROOT', self.root)
        self.patch.start()
        self.publish_patch = patch.object(publish, 'ROOT', self.root)
        self.publish_patch.start()

    def tearDown(self):
        self.publish_patch.stop()
        self.patch.stop()
        self.temp.cleanup()

    def test_complete_alpha_and_checksums(self):
        archive = pack.package(self.root / 'build', self.root / 'out', True)
        with zipfile.ZipFile(archive) as bundle:
            names = bundle.namelist()
            for entry in ('README.md', 'README.fr.md', 'VERSION.md', 'VERSION.fr.md'):
                self.assertTrue(any(n.endswith('/' + entry) for n in names), entry)
            self.assertTrue(any(n.endswith('/ALPHA.txt') for n in names))
            self.assertTrue(any(n.endswith('/avcodec-1.dll') for n in names))
            self.assertTrue(any(n.endswith('/Licenses/FFmpeg/sources/ffmpeg.tar.gz') for n in names))
            self.assertTrue(any(n.endswith('/ControlPlugins/Gamepads.cyctl') for n in names))
            self.assertTrue(any(n.endswith('/Controllers/Profiles/mackie-control.json') for n in names))
            self.assertTrue(any(n.endswith('/Controllers/Synths/midi-standard.json') for n in names))
            self.assertTrue(any(n.endswith('/Licenses/CyUI/LICENSE') for n in names))
            self.assertTrue(any(n.endswith('/Licenses/CyModelHub/LICENSE-MIT') for n in names))
            self.assertTrue(any(n.endswith('/Licenses/CyUI/third_party/jetbrains-mono/OFL.txt') for n in names))
            self.assertTrue(any(n.endswith('/Licenses/CyUI/third_party/texteditor/LICENSE') for n in names))
            for entry in ('Documentation.html', 'DocAI.md', 'DocData/data.js', 'DocData/viewer.js', 'DocData/media-image.js', 'DocData/media-graph.js', 'DocData/routes.json', 'DocData/assets/studio-en.png', 'DocData/assets/studio-fr.png', 'DocData/Licenses/CyDoc-MIT.txt'):
                self.assertTrue(any(n.endswith('/Documentation/' + entry) for n in names), entry)
            self.assertFalse(any('/.CyDocBuild/' in n or '/docs/manual/' in n or n.endswith(('.cpp', '.h', '.py')) and '/Documentation/' in n for n in names))
        self.assertEqual(len(publish.verified_assets(self.root / 'out')), 3)
        archive.write_bytes(b'corrupt')
        with self.assertRaises(ValueError):
            publish.verified_assets(self.root / 'out')

    def test_native_package_has_no_juce_requirement(self):
        archive = pack.package(self.root / 'build', self.root / 'out', True)
        with zipfile.ZipFile(archive) as bundle:
            self.assertFalse(any(n.endswith('/JUCE_LICENSE.md') for n in bundle.namelist()))
            self.assertTrue(any(n.endswith('/Licenses/CyAudioCore/LICENSE') for n in bundle.namelist()))

    def test_personal_projects_and_models_are_not_packaged(self):
        for name in ('templates/private-piano.cydaw', 'templates/Audio/private.wav',
                     'content/factory/Sound Models/private-model.json'):
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'personal content')
        archive = pack.package(self.root / 'build', self.root / 'out', True)
        with zipfile.ZipFile(archive) as bundle:
            self.assertFalse(any('private' in name for name in bundle.namelist()))

    def test_stale_juce_payload_is_rejected(self):
        for name in ('Licenses/JUCE/JUCE_LICENSE.md', 'JUCE_LICENSE.md',
                     'juce_audio_basics.dll', 'tools/JUCE/modules/juce_core.h'):
            with self.subTest(name=name):
                file = self.root / 'build' / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_bytes(b'stale framework payload')
                try:
                    with self.assertRaisesRegex(ValueError, 'Retired JUCE payload'):
                        pack.package(self.root / 'build', self.root / 'out', True)
                finally:
                    file.unlink()
        self.assertFalse((self.root / 'out').exists())

    def test_missing_reader_data_fails(self):
        (self.root / 'build/Documentation/DocData/data.js').unlink()
        with self.assertRaises(ValueError):
            pack.package(self.root / 'build', self.root / 'out', True)

    def test_missing_manual_figure_fails(self):
        (self.root / 'build/Documentation/DocData/assets/studio-en.png').unlink()
        with self.assertRaises(ValueError):
            pack.package(self.root / 'build', self.root / 'out', True)

    def test_missing_codec_fails_before_packaging(self):
        (self.root / 'build/avcodec-1.dll').unlink()
        with self.assertRaises(FileNotFoundError):
            pack.package(self.root / 'build', self.root / 'out', True)

    def test_missing_cyui_licence_fails_before_packaging(self):
        for name in ('LICENSE', 'third_party/jetbrains-mono/OFL.txt'):
            with self.subTest(notice=name):
                notice = self.root / 'build/Licenses/CyUI' / name
                content = notice.read_bytes()
                notice.unlink()
                try:
                    with self.assertRaises(FileNotFoundError):
                        pack.package(self.root / 'build', self.root / 'out', True)
                finally:
                    notice.write_bytes(content)

    def test_missing_modelhub_client_licence_fails_before_packaging(self):
        (self.root / 'build/Licenses/CyModelHub/LICENSE-MIT').unlink()
        with self.assertRaises(FileNotFoundError):
            pack.package(self.root / 'build', self.root / 'out', True)

    def test_retry_finds_existing_draft(self):
        existing = {'id': 42, 'tag_name': 'v2-0.79.0-alpha.1', 'draft': True,
                    'assets': [{'name': 'already-uploaded.zip'}]}
        request = lambda method, url: [existing]
        self.assertIs(publish.find_release(request, 'https://api.example', existing['tag_name']), existing)
        self.assertIsNone(publish.find_release(request, 'https://api.example', 'v2-0.79.0-alpha.2'))

    def test_only_versioned_alpha_tags(self):
        self.assertEqual(publish.check_tag('v2-0.79.0-alpha.1'), '0.79.0')
        for tag in ('v0.79.0', 'v2-0.79.0', 'v2-0.80.0-alpha.1', 'v2-0.79.0-alpha.0', '../alpha'):
            with self.assertRaises(ValueError):
                publish.check_tag(tag)


if __name__ == '__main__':
    unittest.main()
