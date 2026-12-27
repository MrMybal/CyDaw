# CyDaw — Version notes

[Back to README](README.md) · [Français](VERSION.fr.md)

## 0.79.5 · Alpha · Windows and Linux

- Record and draw MIDI controllers (CC 0–119), pitch bend and channel pressure in a clip. Overdub just the part you change. The curves follow the clip when you loop it, copy it or move it to the Launcher.
- Exchange controller curves through MIDI files and import them from REAPER and Ardour. VST3 and LV2 instruments receive the controllers they support.
- Open and save large projects faster. Undo a Launcher move in one step, including the notes and automation.
- Reconnect MIDI inputs after a port number changes. CyDaw remembers an unavailable input and opens it when it returns.
- Keep favourites and ratings when a sound bank is offline. If the system cannot move a file to the recycle bin, CyDaw leaves it in place.

[Release and downloads](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.5).

## 0.79.4 · Alpha · Windows and Linux

- Open clips in separate windows, automate MIDI clips and route a hardware synth’s audio back to its instrument track.
- Edit a graph during playback. Turn a group of nodes into a reusable function.
- Find sounds, presets, instruments and models in one library, with 76 new sound effects presets.
- Open M4A, AAC and WMA files. Offline exports wait for samples to load. This release also improves timing and project recovery.
- The assistant, CLI and native MCP now share 64 functions in 15 categories. The 14 additions cover MIDI clips and notes, automation, graph editing, device parameters, samplers, master gain, project copies and offline renders. Keep the render job ID to check progress after reconnecting or to cancel the render.
- The Python MCP bridge now offers 173 commands, including hardware synth control and multi-clip editing.

[Release and downloads](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.4).

## 0.79.3 · Alpha · Windows and Linux

- CyMCPSDK 0.8.0, with 50 application functions discoverable on demand across 13 categories.
- Embedded Code Mode is enabled by default in the supplied builds. Chain several application APIs and return only useful data; set `CYDAW_MCP_CODE_MODE=0` to use the standard gateway.
- The documentation index is enabled by default. Discover the shipped agent guide and complete CyDoc manual without loading their contents at startup. Set `CYDAW_MCP_DOCUMENTATION=0` to disable it or configure a custom index.
- Native result grep with context and pagination over retained results, preserving access profiles, schemas, cancellation and ownership.
- Updated CLI examples, offline English/French help and local Windows/Linux packages.

[Release and downloads](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.3).

## 0.79.2 · Alpha · Windows and Linux

Native Windows x64 and Ubuntu 24.04 x64 release. The application remains experimental.

- CyInstaller 0.1.0 (official release revision 410d520) with explicit GitHub-mode updates: HTTPS and SHA-256, without publisher signatures or signing keys.
- Windows setup, Linux .run/.deb and complete autonomous portables, each using its own `_cyinstall` engine. Portable settings, data and documents stay under UserData and survive folder moves, updates and rollback.
- Current CyUI 1.3.0 integration, CyModelHub model catalogue and native Linux desktop support. No macOS application package is supplied.
- CyDoc 0.2.0 bilingual offline manual, clearer learning paths, worked steps and accessible diagrams/graph.
- Earlier local Ed25519 preparations require an explicit fresh-install migration; an ordinary update cannot lower their trust policy. See [installation and updates](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/setup/updates).

[Release and all downloads](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.2). Hardware audio/GPU behavior and third-party plugins still depend on the user’s system; consult the manual’s known limits.

## 0.79.1 · CyInstaller · local preparation

- Installation and updates delegated to CyInstaller 0.1.0, with Ed25519 signed metadata, startup confirmation and rollback.
- **Help > Check for updates** uses the installed engine. Portable copies offer setup handoff; existing settings and projects stay in place.
- CyMCPSDK 0.7.5 with public MCP advertisements and discovery fixes `35d2d4f`.
- CyInstaller packages are produced locally by `tools/release_cyinstaller.py`; these signed validation packages were not publicly published.

**0.79.0 · Alpha 4 · Windows x64**<br>
**Release tag `v2-0.79.0-alpha.4`**

CyDaw is the public product name. Build targets, the executable `CyDAW 2.exe` and versioned release tags retain internal naming.

## Alpha 4 · Local MCP access profiles

- CyMCPSDK 0.7.2 adds four local MCP access profiles. **Free** is the default when no profile was selected. After enabling the server, the loopback address is enough to connect and edit a session.
- **Local controlled** checks session permissions, **Token only** requires a bearer token and **Protected** requires both the token and permission to edit. Saved selections carry over.
- Use **Help → AI assistant → Enable local MCP**, then **Copy address**. Argument validation still applies. The bilingual offline guide documents the profiles and command-line options.

[Alpha 4 source history](https://github.com/MrMybal/CyDaw/tags) · retired downloads

## Alpha 3 · AI assistant and automation

- Open **Help → AI assistant** to connect to a supported API or local model service. The chat, `cydawctl` and the local MCP endpoint share 50 tools.
- Control graphs, Cinema, DJ Mix, Foundry and Plugin Workshop alongside Studio. Session changes require **Allow session edits**. Import and export tools use the selected media and export folder.
- The portable package includes the CLI, the CyMCPSDK notices and the updated English/French offline guide. [Assistant and MCP guide](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/mcp).

[Alpha 3 source history](https://github.com/MrMybal/CyDaw/tags) · retired downloads

## Alpha 2 · Instruments and session delivery

Play VST3 and CLAP instruments from MIDI and route their additional outputs to the mixer. The update also introduced tempo mapping and session rendering. [Alpha 2](https://github.com/MrMybal/CyDaw/tree/v2-0.79.0-alpha.2).

## Alpha 1 · Native audio engine

This Alpha replaces the JUCE integration with **CyAudioCore**, using its **CyDSP** dependency for native DSP. The desktop, isolated plugin worker, audio/MIDI devices, file codecs and native VST3/CLAP/LV2 exports build without JUCE. Obsolete JUCE adapters, editors and authoring tools have been removed; historical comparison reports remain available.

- WASAPI and ASIO through the application-side PortAudio/GPL SDK integration.
- Isolated VST3, CLAP, LV2 and JSFX hosting, including plugin sleep support.
- Direct controller/MIDI bridge for the computer keyboard and programmable controllers.
- Named device controls, clearer library filtering, Master/bus automation in Arrangement and wider MIDI editor zoom.
- Configurable interface frame rate and integrated Windows title controls.
- Fixed ASIO CUE returns, exact-length WAV recording and silence after DJ pause across Studio/Cinema transitions.
- Illustrated English/French CyDoc help, available offline in the complete archive.

[Alpha 1](https://github.com/MrMybal/CyDaw/tree/v2-0.79.0-alpha.1).

Extract the complete ZIP and keep its DLLs, documentation, fonts and notices beside the executable. Factory sample banks are downloaded separately. Personal test projects and unfinished sound models are excluded.

## Validation and remaining limits

See the [native release report](docs/NativeRelease.fr.md), [comparison results](docs/CyAudioCoreComparison.fr.md), [CUE/export update](docs/CyAudioCore040Update.fr.md) and [cross-mode audio fix](docs/CinemaDcFix.fr.md).

The migration does not promise bit-identical rendering of every old project. The historical project 08 comparison still has an approximately **0.49 dB** chain-level difference, and a first-block reload difference remains. These findings are preserved. The historical 0.79.0 release contained no Linux/macOS application builds; 0.79.2 adds Ubuntu 24.04 support; macOS plugin export remains deferred. Native plugin compilation requires the source tree and suitable C++ tools. Plugin compatibility and project imports must be checked with the user's own material.

The previous JUCE main is preserved by `archive/juce-main-2026-11-17`. Retired release downloads have been removed. Their [Git tags and source history](https://github.com/MrMybal/CyDaw/tags) remain available.
