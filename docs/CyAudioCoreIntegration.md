# CyAudioCore integration

CyDaw's production Windows desktop and isolated plugin worker configure and
build without JUCE. CyAudioCore owns the CyDSP numerical dependency. The DAW
uses `cyaudio` service APIs and `cydsp` processors, including internal/exported
instruments and effects. Neither sibling repository is modified by this port.

Release dependency revisions: CyAudioCore `42dfba10a04b1d597c1d3cfd3c6190e79e576f10`
(0.2.1 and later corrections), CyDSP `0ff7a8693103724153b02c79985dc7b4b2fbd51b`
(0.4.7 and later corrections), and
CyUI `7a793e9281e78572818d85e9cf856d779a7792a1`. CI uses exact commits.
See the [current update acceptance](CyAudioCore047Update.fr.md), the
[0.4 update acceptance](CyAudioCore040Update.fr.md),
[DJ/Cinema cross-mode fix](CinemaDcFix.fr.md) and [native release report](NativeRelease.fr.md).
Earlier [plugin sleep acceptance](CyAudioCorePluginSleep.fr.md),
[15 November SDK update](CyAudioCore032Update.fr.md) and
[numerical integration](CyDSPNumericalReuse.fr.md) retain their dated evidence.
The sibling repositories are read-only; builds use immutable commit snapshots.

The earlier [JUCE retirement snapshot](reports/JuceRetirementSourceSnapshot.json)
and [13 November integration report](CyAudioCoreIntegrationReport.fr.md) describe
their dated revisions and acceptance results. They are preserved as historical
evidence, not substituted for testing this newer build.

The [example-project audio comparison](CyAudioCoreProjectAudio.fr.md) records
100 callback renders against frozen JUCE, plus controlled effect/MIDI checks.
It confirms signal output and near-identical isolated effects while retaining
measured differences in full-project execution; this is not blanket audio
equivalence approval.

## Production architecture

- The Win32 main window, message loop and D3D11 ImGui surface are native. CyUI
  supplies controls, audio views, nodes, source editing, images and inspector UI.
- The application owns documents, UTF-8 text, JSON/XML, files/streams, timers,
  threads, TCP/UDP/OSC, processes, clipboard, file dialogs, HTTP streams and ZIP
  readers. These are original OS/standard-library adapters, not JUCE source or
  a renamed JUCE namespace. nlohmann JSON, pugixml, miniz and stb keep their notices.
- DeviceManager uses Core audio/MIDI drivers; physical channel masks remain
  distinct from dense client channel indices. The callback publishes Core host
  clock anchors. Source transport uses Core; rendered-source paging and the
  stereo voice scheduler are application adapters around numerical/Core services.
- Audio readers/writers, samples and recording use Core. Metadata intentionally
  preserves existing `cydsp.format`/`cydsp.metadata` keys and project vocabulary.
- Aligned sample storage, vector operations, FFTs, resampling and numerical DSP
  use CyDSP through CyAudioCore. Existing musical processors retain their sound
  and parameter identities. New SDK algorithms are not automatically new UI nodes.
- Native VST3/CLAP/LV2/JSFX instances use the SDK isolated provider directly
  from the application. `CyDAWPluginWorker --cydsp-worker` is the sole child
  containing foreign plugin code: one persistent worker per instance. The
  parent owns a prepared, nonblocking `sameCycle` stream adapter, with one
  declared quantum of pipeline latency plus the plugin's intrinsic latency.
  Partial application blocks retain their sample positions and automation
  offsets; late tickets are discarded rather than played at another position.
  State/preset/reconfiguration waits happen only on the quiesced control owner.
  Editor commands also hand off the audio owner because current SDK window RPCs
  invalidate pending same-cycle tickets. Application event/frame dispatch is
  deferred while SDK controls pump native messages. The Windows worker avoids
  an extra console-host process without losing redirected CLI probe output.
  The old file-backed bridge is retained for the passthrough fixture and the
  optional Linux Wine/UMU Windows-guest path; that cross-OS path still nests
  isolation and has not been migrated or tested by this Windows campaign.
  Historical project state keeps its bounded compatibility codec. See the
  [single-worker acceptance](CyAudioCoreSingleWorker.fr.md).
- LV2 preset discovery uses the Core-bundled Lilv runtime. Detailed JSFX syntax
  diagnostics use the same Core-bundled ysfx runtime. These workarounds should
  become public Core APIs; they do not add a second VM or host implementation.
- Generated native VST3/CLAP/LV2 exports use their official format SDKs and the
  shared engine/CyUI renderer. No production target loads JUCE during CMake.
- Video/filmstrip/audio extraction stays with the existing shared FFmpeg SDK.
  The local CyDoc reader, translations, media and build/export pipeline remain.

## Windows builds

Requirements are in the README. Native acceptance tests require Python 3.12+
for extensible PCM WAV support; install `tests/requirements-native.txt` for
Cinema image/codec and numerical companion checks. Default sibling locations are `../CyAudioCore`
and `../CyDSP`; override `CYDAW_CYAUDIOCORE_SOURCE_DIR` and
`CYDAW_CYDSP_SOURCE_DIR`. Corresponding environment variables supply clean-build
CI defaults. No implicit fetch of another audio-library revision occurs.

```powershell
cmake --preset cyaudio-desktop
cmake --build --preset cyaudio-desktop --parallel 6
ctest --preset cyaudio-desktop --output-on-failure
```

For an existing local CyUI checkout add
`-DFETCHCONTENT_SOURCE_DIR_CYUI=D:/_Project/CyImgui_Interface` at configure.
`CYDAW_ENABLE_ASIO=ON` enables CyDaw's application-side GPL ASIO driver using
PortAudio. Its provenance, original notices and corresponding sources stay
outside the MIT siblings and travel with builds/packages. `OFF` gives an
SDK-free WASAPI/DirectSound build. Never enable global fast-math/AVX flags;
CyDSP owns its per-kernel ISA dispatch.

The historical JUCE build options and unused implementation files have been removed.
Use `archive/juce-main-2026-11-17` for the previous main; dated comparison
reports and their measurements are retained. A fresh Windows build's generated
dependency graph and all active application/authoring sources are checked by
`tests/no_juce_build_check.py` for JUCE includes, types and libraries.

## Validation and distribution

The historical 13 November retirement acceptance passed: its 119-case native suite has no failures;
its optional Batterie skip was separately exercised with the installed bank.
The strict sampler/Batterie checks, actual Fireface ASIO four-format application
session, native CLAP/LV2/VST3 exports, 47 official VST3 validator tests, five plugin
windows and eight packaging tests passed. See
[the acceptance manifest](reports/JuceRetirementAcceptance.json) for evidence
paths and limits. No JUCE includes or libraries occur in the generated 41-project
production dependency graph.

```powershell
python -m pip install -r tests/requirements-native.txt
python tests/no_juce_build_check.py build/cyaudio-native-desktop
# Native Audio Probe is in Release, not in a JUCE artefacts directory:
& 'build/cyaudio-native-desktop/Release/CyDAWAudioProbe.exe' --open-type ASIO --open-device Fireface --sample-rate 48000 --block-size 1024 --output-only --run-silent-ms 300
python tools/package_v2_test.py --build-dir build/cyaudio-native-desktop/CyDAW2_artefacts/Release --output output/cyaudio-native-package --alpha
```

Choose a block size actually advertised by the ASIO driver/control panel;
1,024 is the currently installed Fireface setting, not a universal requirement.


Run automated desktop scenarios with isolated `APPDATA`/`LOCALAPPDATA`, recovery
disabled, and silent output. Some optional factory-instrument tests need installed
banks; `CYDAW_BANKS_DIR` can point at an existing read-only sample bank for those
instrument-only checks. Do not run bank-installation tests against a personal
bank directory. Tests synthesize their other audio assets locally.

The native/alpha workflows check out tested dependencies using
`.github/actions/audio-dependencies`; private access requires
`CYDAW_DEPENDENCIES_TOKEN`. Release publication is an explicit workflow dispatch after the tested migration is merged into `main`.
Packaging no longer requires a JUCE checkout/notice. It still verifies offline
CyDoc resources, FFmpeg runtimes/corresponding sources and all native dependency
notices. Ignored personal templates and unfinished sound models are never collected into Alpha packages. The old `--juce-source` packaging switch is removed.

The application executable remains `CyDAW 2.exe` internally for existing scripts;
its user-facing product name is CyDaw. Runtime files stay beside the executable.
Linux/macOS desktop UI, physical latency, microphone recording, MIDI hardware
hotplug and installed third-party plugin interoperability require separate
platform/device acceptance. A compiled Windows desktop is not a claim that those
hardware combinations have all been exercised.

## Paired JUCE comparison

The [controlled Windows comparison](CyAudioCoreComparison.fr.md) measures the actual old JUCE desktop against the native product. It identifies higher live CPU use, delayed sample-library readiness and shared pre-existing CUE/Cinema-export issues. Dependency retirement is complete; performance equivalence is not established. No audio implementation was changed during that comparison.

## CPU attribution after the comparison

The [application CPU diagnostic](CyAudioCoreCpuDiagnostic.fr.md) separates the UI thread, live audio, worker IPC and vector backends. It includes controlled null-driver UI experiments and repeated ASIO measurements. The global CPU regression must not be attributed to SDK DSP kernels without this thread/function breakdown. Production audio code and sibling dependencies are unchanged by this campaign.

## Direct UI comparison and benchmark corrections

The [paired UI investigation](CyAudioCoreUiPair.fr.md) measures both frozen executables with matching layout, panels and a common frame ceiling. It identifies hidden-window pacing and Windows special-folder layout resolution differences. It also corrects duplicate-name workload targeting: the historical FX case was a serial 48-effect chain, while the new indexed case checks three effects on each of 16 tracks. Historical numbers remain evidence of those original processes; they do not establish identical visual workload or a DSP-kernel regression.

## Automatic plugin sleep

CyAudioCore `f9b0c81` is now the minimum for sleep diagnostics. Rebuild the parent
and SDK worker together. The [sleep integration acceptance](CyAudioCorePluginSleep.fr.md)
checks silent suspension, audio/automation/transport wake, finite tails, offline
processing and application state restore. Native status counters describe skipped
DSP blocks; they are not CPU percentages.
