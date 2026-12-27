<table width="100%">
  <tr>
    <td width="300" align="left" valign="top">
      <a href="https://mrmybal.github.io/CyDaw/">Website</a><br>
      <a href="https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/welcome">Manual</a><br>
      <a href="https://github.com/MrMybal/CyDaw">GitHub</a><br><br>
      <sub>README</sub><br>
      <a href="README.md">English</a> · <a href="README.fr.md">Français</a>
    </td>
    <td width="400" align="center" valign="middle">
      <a href="https://mrmybal.github.io/CyDaw/"><img src="resources/branding/cydaw-logo-512.png" alt="CyDaw" width="128"></a>
    </td>
    <td width="300" align="right" valign="top">
      <p><sub>Application license</sub><br><a href="LICENSE"><strong>AGPL-3.0</strong></a></p>
      <p><sub>Version</sub><br><a href="VERSION.md"><strong>0.79.5 · Alpha</strong></a><br><strong>ALPHA</strong></p>
      <p><a href="https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-win-x64-setup.exe"><strong>Download</strong></a><br><sub>Windows x64 · offline setup</sub></p>
    </td>
  </tr>
</table>

<h1 align="center">CyDaw</h1>

**CyDaw** is an open-source digital audio workstation for musicians, sound designers and audio creators. Compose and arrange music, perform a DJ set, edit recordings, work to picture or build your own instruments and effects.

> **ALPHA · 0.79.5**
>
> Experimental Windows/Linux x64 release for testing and feedback. Read the [version notes and known limitations](VERSION.md).

Record a sustain pedal or draw a pitch bend in a MIDI clip. The curves follow the notes when you copy or loop the clip, and travel with them in MIDI files. [Try the controller lanes](.CyDocBuild/manual/en/midi.md).

[![CyDaw Studio with MIDI arrangement, native instruments and effects](docs/images/cydaw-studio.png)](docs/images/cydaw-studio.png)

## About CyDaw

### One project, several ways to work

| Workspace | What you can do |
| --- | --- |
| **Studio** | Arrange audio and MIDI, launch clips/scenes, edit notes and automate a mix. |
| **DJ mix** | Perform with two or four decks, hot cues, loops, sync, EQ, effects, crossfader and headphone cueing. |
| **Foundry** | Cut and assemble recordings, adjust gains/fades, reverse, stretch, process and render multitrack audio. |
| **Cinema** | Place sounds against video frames; organise editable audio/MIDI sub-tracks in bus containers and mix the soundtrack. |
| **Processing** | Reuse audio/MIDI processing steps, audition before/after and apply them to clips. |
| **Plugin workshop** | Design module graphs, publish controls/presets, draw interfaces and export reusable devices or native plugins. |

[![DJ mix with two decks, waveforms and a central mixer](.CyDocBuild/assets/dj-en.png)](.CyDocBuild/assets/dj-en.png)

### Instruments, effects and modulation

Start with native synthesis: **Prisme**, **Ambre**, **Colosse**, **Mosaïque**, **Nébuleuse**, **Opale**, **Quartz**, **Saphir**, **Onyx**, **Alliage**, **Argile**, **Dérive**, **Bronze**, **Jade**, **Tirette**, **Silex** and **Kick** cover wavetable, analogue, FM, phase distortion, atmospheric textures, resonant objects, organ, modelled keys and synthesized percussion.

The sampler supports zones, velocity layers, round robin, SFZ controllers/articulations and disk streaming. Batterie, Drum Machine, Instrument Layer, Instrument Selector and Nuée provide kits, per-key instruments, layers, switching and granular sound. Factory sample instruments are downloaded separately; sound models may be absent from the release.

[![Colosse wavetable synthesizer with filters and envelopes](docs/images/cydaw-colosse.png)](docs/images/cydaw-colosse.png)

Build track chains with native EQ, compression, limiting, saturation, delays, reverbs, amp/cabinet/microphone processing, creative audio effects and MIDI effects. Pression, Fournaise, Écho Bande, Velours, Patine, Halo, Tranche, Finition and Sonomètre provide focused mixing tools. LFOs, envelopes, steps, random sources, macros and followers modulate device parameters. Containers organise serial, parallel, mid/side, multiband and selectable chains.

### From a graph to your own tool

Connect typed audio, MIDI and control ports, expose parameters and prepare presets. Rewire the graph while it plays: changes fade in without a click, and echoes, envelopes and held notes carry on. Design the full editor and compact device card separately. Export an editable `.cydawdevice` for another compatible CyDaw installation, or build **VST3, CLAP and LV2** with the required compiler/SDKs. Windows and Linux x64 export targets are documented; cross-compilation alone does not validate a plugin in a Linux host. macOS export is deferred.

[![CyDaw graph connecting a wavetable instrument, envelope, gain and voice filter](website/assets/workshop-showcase.png)](website/assets/workshop-showcase.png)

## Features

- **Audio and MIDI editing:** timeline zoom, clip splitting/resizing, takes/comping, time stretching, piano roll, note expression and automation.
- **Mixing and routing:** buses, sends, sidechains, latency compensation, mono-to-7.1 track formats and virtual I/O.
- **External instruments and effects:** play **VST3 and CLAP** instruments from a keyboard or MIDI clips. Route additional instrument outputs to separate mixer channels. Isolated audio effects support **VST3, CLAP, LV2 and JSFX**, with a built-in JSFX editor.
- **Transport sync:** MIDI Clock, MTC/MMC, JACK Transport and Ableton Link with compatible peers. Protocols share different timing data; transport sync does not carry audio.
- **Controllers:** learn MIDI/OSC mappings, gamepad or computer-keyboard controls, ranges, curves and bidirectional feedback.
- **Project interchange:** readers for Ableton Live, Bitwig, Studio One, REAPER, FL Studio, Ardour, LMMS, Zrythm, DAWproject and AAF; fidelity varies. Read the import report and compare against a reference render.
- **Sound library:** local folders and downloadable banks, categories, favourites and tempo/key filters; optional description search uses a separately downloaded model.
- **AI assistant and automation:** **Help → AI assistant**, `cydawctl` and local MCP share 64 functions across 15 categories for Studio, graphs, Cinema, DJ Mix, Foundry and Plugin Workshop. Enable local MCP, then copy its address and its token to connect; the **Free** profile needs the address alone. [Assistant and MCP guide](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/mcp).
- **English and French:** application UI and illustrated documentation, with HTML navigation, search, images and diagrams.

## Sound banks and documentation

Samples are not stored in this repository. Open **Options > Sound banks** to download the free banks to a location you choose. The repository supplies maps/catalogues; [factory credits and licenses](content/factory/LICENCE.txt) identify their sources. Copy external media separately when transferring projects or editable devices.

Open **Help > User manual** or press **Ctrl+F1** for the manual that matches your build. CyDoc opens `Documentation/Documentation.html` and reads its local `DocData/` folder, so it works offline. The online copy updates when GitHub Pages is deployed. [English documentation](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/welcome) · [Documentation française](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/welcome).

Start with [your first sound](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/welcome/first-project), [audio setup](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/setup) or [troubleshooting](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/troubleshooting). The locally generated CyDoc 0.2.0 manual offers guided paths, steps with expected results, accessible diagrams and a signal-flow graph with a text view. **Ctrl+Shift+F1** opens contextual help; plain **F1** selects Studio Arrangement.

---

## Installation

**Already using CyInstaller?** Save your project and choose **Help → Check for updates**. For a managed portable copy, you can also run **CyInstallerUpdate** in its folder. [Download the offline manual](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-documentation.zip) to read it separately.

**Alpha 0.79.5** supports Windows 10/11 x64 and Ubuntu 24.04 x64. [All downloads and SHA-256 checksums](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.5).

| System | Offline installer | Autonomous portable |
| --- | --- | --- |
| Windows x64 | [Setup .exe](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-win-x64-setup.exe) | [Portable ZIP](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-win-x64-portable.zip) |
| Ubuntu 24.04 x64 | [.run](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-linux-x64-setup.run) · [.deb](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-linux-x64.deb) | [Portable ZIP](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-linux-x64-portable.zip) |

Run the setup or extract the whole portable ZIP into a writable folder. For a local .deb use `sudo apt install ./CyDaw-0.79.5-linux-x64.deb`; no publisher APT repository is added. Launch CyDaw, select the audio device/output pair, then download wanted sound banks in Options. Portable user state lives inside UserData; move the complete folder.

Windows setup and Linux .run now propose **CyDaw** as the final folder name and let you choose another writable destination, with the permissions required by the chosen scope. Existing installations keep their actual location, including an older `CyDaw-CyInstaller` folder. To change it, follow the [data-preserving reinstall procedure](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/setup/updates). Native .deb packages remain managed by APT under `/opt/mrmybal.cydaw`.

**Help > Check for updates** uses this installation or portable copy’s own CyInstaller engine. Updates use GitHub over HTTPS and SHA-256, with no cryptographic publisher signature. Earlier signed local test installations require a fresh-install migration; [read the update guide](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/setup/updates). Keep projects and source media backed up.

## Source, build and required libraries

> **Native audio engine:** the audio integration now uses **CyAudioCore**, which manages
> **CyDSP** internally for numerical DSP, including the internal/exported plugins.
> The Windows desktop and isolated plugin worker build without JUCE. Audio/MIDI,
> files and VST3/CLAP/LV2/JSFX hosting use CyAudioCore; the interface uses CyUI. See the
> [build and integration guide](docs/CyAudioCoreIntegration.md) and the
> [current validation and remaining limits (French)](docs/NativeRelease.fr.md).

[Local release packaging guide](.cyinstaller/README.md).

<details>
<summary><strong>Windows source build</strong></summary>

Requirements: **Visual Studio 2022** with C++ tools/Windows SDK, **CMake 3.24+**, **Git/Git LFS**, **Python 3.12+** and **Node.js 22+/npm** for documentation. CMake fetches pinned CyUI sources; CyAudioCore manages the CyDSP dependency. CyUI checkout requires access if its repository is restricted. Prepare the shared FFmpeg SDK separately. NASM enables native EEL2 code generation; without it ysfx uses its portable interpreter.

```powershell
git lfs install
git clone https://github.com/MrMybal/CyDaw.git
cd CyDaw
python tools/setup_ffmpeg.py
cmake --preset desktop-windows-wasapi -DCYDAW_BUILD_V2=ON
cmake --build build/windows-wasapi --config Release --target CyDAW2
& '.\build\windows-wasapi\CyDAW2_artefacts\Release\CyDAW 2.exe'
```

The build also prepares the plugin worker and offline documentation. To build all configured targets and run checks:

```powershell
cmake --build --preset desktop-windows-wasapi --parallel 2
ctest --preset desktop-windows-wasapi --parallel 2
```

See [build/test usage](docs/V2_TEST_BUILD.md), [CyUI configuration](src/v2/CyUI.cmake), [FFmpeg setup](third_party/FFMPEG.md) and [documentation generation](.CyDocBuild/README.md). Other audio backends and plugin-export toolchains have separate prerequisites. The WASAPI preset disables ASIO/JACK audio backends; JACK Transport is a separate integration. See [plugin formats and export](docs/PLUGIN_FORMATS.md).

</details>

---

## License

CyDaw is distributed under the [GNU Affero General Public License v3](LICENSE) (AGPL-3.0). The project is maintained by Cyberalien. Third-party libraries, sound banks and scripts retain their own terms.

### Third-party libraries

| Library · source | License · terms | Use / scope |
| --- | --- | --- |
| [CyAudioCore](https://github.com/MrMybal/CyAudioCore) / [CyDSP](https://github.com/MrMybal/CyDSP) | MIT (original library sources); third-party components retain their own terms | Audio/MIDI, file codecs, sources, plugin hosts and internal numerical DSP. ASIO SDK integration stays in the application. |
| [Dear ImGui](https://github.com/ocornut/imgui) | [MIT](third_party/imgui/LICENSE.txt) | Native UI; bundled stb helpers retain their notices. |
| [CyUI](https://github.com/MrMybal/CyUI) | [MIT](https://github.com/MrMybal/CyUI/blob/6ef01cfcdb197f3a89d64618ce5ef8818c704728/LICENSE) | Shared UI controls and audio views. Source access depends on repository permissions. |
| [CyUI editor components](https://github.com/MrMybal/CyUI) | [MIT and permissive component terms](https://github.com/MrMybal/CyUI/blob/6ef01cfcdb197f3a89d64618ce5ef8818c704728/THIRD_PARTY_NOTICES.md) | ImGuiColorTextEdit, Lexilla, Scintilla headers and SciTE language data. Notices in `Licenses/CyUI`. |
| [CyMCPSDK](https://github.com/MrMybal/CyMCPSDK) | [MIT](https://github.com/MrMybal/CyMCPSDK/blob/e562c731a146d599e3404718ea8414bb5b96b66d/LICENSE) | Built-in chat, native MCP server and CLI. Notices in `Licenses/CyMCPSDK`. |
| [CyModelHub client](https://github.com/MrMybal/CyModelHub) | [MIT](https://github.com/MrMybal/CyModelHub/blob/bda477b76f563fef6b02213fe630a87530399c9f/LICENSE-MIT) | Shared CLAP model catalogue, strict resolution and delegated installation; only the C++20 client is linked. Install the service separately. Notices in `Licenses/CyModelHub`. |
| [CLAP](https://github.com/free-audio/clap) | [MIT](third_party/clap/LICENSE) | Plugin worker host API and native CLAP export. |
| [LV2](https://lv2plug.in/) | [ISC](third_party/lv2/COPYING) | Native export API/metadata; CyAudioCore supplies the LV2 host runtime and its notices. |
| [ysfx](https://github.com/jpcima/ysfx) | [Apache-2.0](third_party/ysfx/LICENSE) | JSFX compiler/runtime inside the isolated worker. |
| [WDL](https://www.cockos.com/wdl/) | [zlib-style](third_party/ysfx/thirdparty/WDL/LICENSE.txt) | EEL2 and LICE used by ysfx. |
| [stb](https://github.com/nothings/stb) / [dr_libs](https://github.com/mackron/dr_libs) | [Public domain or MIT](third_party/ysfx/thirdparty/stb/LICENSE); [public domain or MIT-0](third_party/ysfx/thirdparty/dr_libs/LICENSE) | JSFX image/audio helpers. |
| [Ableton Link 3.1.2](https://github.com/ableton/link) | [GPL-2.0-or-later](third_party/ableton-link/LICENSE.md) | Transport tempo/phase synchronisation. |
| [Standalone Asio](https://github.com/chriskohlhoff/asio) | [Boost Software License 1.0](third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt) | Link networking; unrelated to the Steinberg ASIO audio driver SDK. |
| [JACK2](https://github.com/jackaudio/jack2) | [LGPL-2.1-or-later](third_party/jack-transport/COPYING) | Transport headers; external library/server loaded dynamically when used. |
| [FFmpeg shared libraries](https://ffmpeg.org/) | [LGPL-3.0-or-later and component notices](third_party/FFMPEG.md) | Cinema video, filmstrip and soundtrack decoding; shared Windows SDK, not linked into native plugin exports. |
| [Zstandard](https://github.com/facebook/zstd) | [BSD-3-Clause](third_party/zstd/LICENSE) | Decoding compressed Zrythm project data. |
| [Pugl](https://github.com/lv2/pugl) | [ISC](third_party/pugl/COPYING) | Linux X11/OpenGL native plugin editors; export dependency, not a Linux application release. |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc) | [MIT](https://github.com/MrMybal/CyDoc/blob/9837f815cdaa67e3206f68e15d04f4700f040dbf/LICENSE) | Offline HTML reader; Node.js, marked, Prism and esbuild are documentation build tools. |

This table indexes the main components; it does not replace their transitive notices. Keep `LICENSE` and the archive’s `Licenses/` directory, including `Licenses/CyUI`, `Licenses/FFmpeg` and `Licenses/PluginFormats`. Fonts and codecs also retain their notices. Optional dependencies and build tools do not change CyDaw’s license. See the [format dependencies](third_party/PLUGIN_FORMAT_DEPENDENCIES.md), [transport dependencies](third_party/TRANSPORT_DEPENDENCIES.md) and [FFmpeg terms](third_party/FFMPEG.md).

## References and links

- [Product website](https://mrmybal.github.io/CyDaw/) · [English manual](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/welcome) · [Manuel en français](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/welcome).
- [Version notes](VERSION.md) · [Alpha 0.79.5](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.5) · [All releases](https://github.com/MrMybal/CyDaw/releases).
- [Source repository](https://github.com/MrMybal/CyDaw) · [Issue tracker](https://github.com/MrMybal/CyDaw/issues).

<details>
<summary><strong>Technical references (mostly French)</strong></summary>

- [Interface and control port](docs/V2_INTERFACE.md) · [Architecture](docs/ARCHITECTURE.md).
- [Sampler](docs/SAMPLER.md) · [Synths](docs/SYNTHES.md) · [Prisme](docs/PRISME.md) · [Batterie](docs/BATTERIE.md) · [Kick](docs/KICK_ET_ELECTRO.md).
- [Studio effects](docs/EFFETS_STUDIO.md) · [Mixing effects](docs/EFFETS_MIXAGE.md) · [Creative/MIDI effects](docs/EFFETS_CREATIFS.md) · [Amps and microphones](docs/AMPLIS_ET_MICROS.md).
- [Library](docs/BANQUE_DE_SONS.md) · [Sound models](docs/SOUND_MATCHING.md) · [Audio editing](docs/EDITION_AUDIO.md).
- [Cinema](docs/CINEMA.md) · [Processing](docs/TRAITEMENTS.md) · [Transport sync](docs/TRANSPORT_SYNC.md).
- [Controllers](docs/CONTROLEURS.md) · [Modulators](docs/MODULATEURS.md) · [Containers](docs/CONTENEURS.md) · [MCP](tools/mcp/README.md).

</details>
