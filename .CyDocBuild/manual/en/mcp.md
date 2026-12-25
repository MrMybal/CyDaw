---
id: mcp
title: AI assistant, command line and MCP
description: Use the same CyDaw session tools from the assistant, terminal and an external MCP client.
order: 100
kind: guide
previous: sync
next:
section: Manual / Connections and assistance
revision: 142271f15f169a0f
---

## Open the assistant {#overview}

Open **Help → AI assistant**. Choose an API or a local service such as Ollama or LM Studio. Start the local service separately. The **Detect providers** button checks for compatible configurations and local services. Leave the model field empty to use the provider’s catalogue, or enter an exact model ID. An API key can come from the selected provider’s environment variable or the masked field. Use an explicit key with a custom endpoint.

The provider receives your messages and the results of any tools it calls. Attach files only when you want to send them to that provider. **Stop** cancels the active turn and keeps the partial reply. Enable **Keep local history** before connecting to save the conversation on this computer and use **Restore** to reopen it. The context slider limits what goes to the provider while retaining the stored conversation. Set it to zero for the full history.

## Connect a terminal or MCP client {#native}

In the assistant, select **Enable local MCP**, then **Copy address**. A new installation uses the **Protected** profile: the Streamable HTTP client also needs the token from **Copy token**, and changes nothing until **Allow session edits** is on. An installation that already used MCP keeps its profile. With the **Free** profile, a client only needs `http://127.0.0.1:PORT/mcp`: any process on this computer can then call the registered operations, including edits. The application still validates arguments and media/export destinations.

| Profile | Connection | Session edits over MCP |
| --- | --- | --- |
| Free | Address | Allowed |
| Local controlled | Address | Controlled by **Allow session edits** |
| Token only | Address and bearer token | Allowed |
| Protected | Address and bearer token | Controlled by **Allow session edits** |

The **Local MCP profile** selection is saved for future launches. Stop the server before switching profiles. For Token only and Protected, use **Copy token** and configure `Authorization: Bearer TOKEN`. The chat uses **Allow session edits** independently of the server's profile.

Use the following commands to launch an instance with Free and connect to it. The launch option applies to this instance.

```powershell
& '.\CyDAW 2.exe' --mcp-port=47830 --mcp-profile=free --control-port=0
.\cydawctl.exe --port=47830 list
.\cydawctl.exe --port=47830 describe set_tempo
.\cydawctl.exe --port=47830 call session_status
'{"bpm":132}' | .\cydawctl.exe --port=47830 call set_tempo -
```

Use `--mcp-profile=free`, `local_controlled`, `token_only` or `protected` to override the saved profile for that process. When launching a token profile with `--mcp-port`, set `CYDAW_MCP_TOKEN` to the same random value of at least 32 characters in CyDaw and `cydawctl`. Use `--mcp-allow-edits` to enable edits for the chat and controlled profiles at startup. Save any changes from CyDaw. Use `--silent` for a hidden session with muted speakers. For clients that require stdio, use the Python bridge.

Without `--port`, the CLI can show schemas and query the factory effect catalogue without starting the app:

```powershell
'{"limit":3}' | .\cydawctl.exe call list_factory_effects -
```

Pass inline JSON, `-` for standard input, or `@PATH` for a UTF-8 JSON file. Results go to stdout. Errors go to stderr with a nonzero exit code. `--version` shows the SDK version and source revision.

The chat, CLI and native MCP server share 64 functions in 15 categories. The standard gateway offers five tools to search, describe and call functions, read resources and filter results. Search first with `cy_tools_search`, then load the required schema with `cy_tools_describe` and invoke it with `cy_tools_call`. Use `{"view":"categories"}` for function counts or `{"category":"tracks"}` to search one category. Functions have prefixes such as `tracks.list_tracks`, `session.set_tempo` and `workshop.control`. The console still accepts earlier names with `call` and `describe`. Under a controlled profile, a pure read such as `{"action":"status"}` remains available with session edits disabled. Opening a workspace or selecting a tab counts as an edit.

For large command results, pass `grep:{text,limit:2,context_lines:1}` in `cy_tools_call`. Continue reading with `cy_resources_grep`, the returned `resource.uri` and `nextCursor`, preserving the search options. The application retains the result; do not execute the command again for another page.

Code Mode and the documentation index are enabled by default in the supplied builds. Set `CYDAW_MCP_CODE_MODE=0` before launch to use the standard gateway. With embedded Code Mode, `cy_tools_execute` can chain `await tools.call(...)` calls and return only useful data. Scripts run inside CyDaw without Node.js or a shell. The default documentation index can be disabled with `CYDAW_MCP_DOCUMENTATION=0`; `cy_tools_search({view:"documentation"})` discovers the shipped agent guide and complete CyDoc manual. Only entries marked `readable:true` can be read with `cy_resources_read`. A custom `CYDAW_MCP_DOCUMENTATION_INDEX` JSON file can provide Markdown, CyDoc, HTML, PDF, OpenAPI or custom links and explicitly registered local text resources. Links do not download documents automatically. These options leave the selected access profile in force.

| Workspace | Commands |
| --- | --- |
| Studio | Session and track status, transport, tempo, loop, mix, MIDI tracks and clips, buses and undo |
| [Graphs](doc:graphs) | Read graphs and devices, edit and wire nodes, set parameters, work with modulation, containers and racks |
| [Cinema](doc:cinema) | Use `cinema` for sessions, video and soundtrack, buses, subtrack containers, clips and audio export |
| [DJ Mix](doc:dj) | Use `dj` for decks, cues, loops, grid, mixer, effects, recording and collection |
| [Foundry](doc:foundry) | Use `foundry` for sessions, import, tracks, editing, processing, playback and export |
| [Plugin Workshop](doc:workshop) | Use `workshop` for devices, tabs, links, simulator, export checks, VST3/CLAP/LV2 builds and portable graph export |

For graph tools, use `"track":"track-id:<trackId>"` with the ID from `list_tracks`, or `"track":"workshop"` for the workshop graph. Use `nextOffset` to continue paged lists.

For file commands, choose **Media and export folder** under **Connection**. An automated instance can set `CYDAW_MCP_FILE_ROOT` to an absolute folder before launching CyDaw. Pass absolute file paths inside that folder. Use a fresh destination for file exports and an empty or new directory for plugin exports. To overwrite an existing file, use the application’s save or export controls. Plugin builds use CyDaw’s own source configuration.

Tools are discovered on demand in the assistant and native MCP server. The server’s catalogue cache uses a 30-second TTL by default. Set `--mcp-cache-seconds=0` to disable it, or reconnect to refresh discovery. Live reads and edits always run against the current session. `--mcp-metrics` writes timing, byte counts, status and cache metadata to `%APPDATA%/CyDAW/Assistant/metrics.jsonl`. The log excludes tool arguments, results, messages and credentials.

## Python bridge compatibility {#python-bridge}

CyDAW’s original Python MCP server translates requests into commands on a separate local control port. It retains its existing command catalogue, including note editing, devices and mix export.

## Start from your MCP client {#connection}
1. Build or install CyDAW and locate `CyDAW 2.exe`.
2. Configure your MCP client to launch Python 3 with the supplied `tools/mcp/cydaw_mcp_server.py` script as its argument. Communication with the client uses standard input/output.
3. Set `CYDAW_EXE` to the executable path if automatic discovery does not find your installation. Set `CYDAW_CONTROL_PORT` when the default port `47820` is unavailable.
4. Connect and request `status` before making edits. The bridge can launch the application when needed.

The application listens on `127.0.0.1`; `--control-port=N` changes the port and `--control-port=0` disables it. Every request carries a token: CyDAW draws one per session and leaves it in its settings folder (`CyDAW/control-47820.token`), in a file only your user account can read. The bridge reads it by itself, so there is nothing to configure. Set `CYDAW_CONTROL_TOKEN` for both programs to impose a token of your own.

## Operate a session {#workflow}
Start by checking the project, active workspace and transport. Ask the client to create or select a track, add an instrument or effect, then adjust the intended parameter. Use the returned track/node IDs rather than assuming a track’s visual position is its identity. Confirm a render’s destination before calling `export_mix`.

Use `graph.graph_edit` to inspect or rewire a graph during playback. To export a mix, call `render.render_arrangement` once and keep the returned `jobId`. After reconnecting, pass it to `render.render_status` to check progress or to `render.cancel_render` to stop the job.

`render_arrangement` writes a 48 kHz, 24-bit WAV by default. The extension of `path` selects WAV, FLAC, AIFF or OGG. `sampleRate` ranges from 44100 to 192000. `bitsPerSample` accepts 16, 24 or, in a WAV only, 32 (floating point). For one file per track, use `stems: true` with an existing folder and `format`. `render_status` confirms the format, rate and resolution once the files are verified.

`foundry` and `cinema` refuse to `close` a session that is not saved. Save it first, or pass `discard: true` to lose the changes. The Python bridge has its own catalogue of 173 commands. Use `external_synth` to configure the MIDI output and audio return of a hardware synth. The bridge also offers `missing_files` to find a project’s missing sounds and plug-ins, `arrangement_edit` to copy, paste, split or trim several clips, and `question` to read and answer the confirmation on screen.

For example, ask the chat to list the buses and subtracks in the open Cinema session. The equivalent read-only CLI call is `cinema` with `action: status`. Use `dj`, `foundry` or `workshop` with the same action to inspect those workspaces. To inspect the active Workshop device graph, use `get_track_graph` with `track: workshop`.

```powershell
'{"action":"status"}' | .\cydawctl.exe --port=47830 call cinema -
'{"track":"workshop"}' | .\cydawctl.exe --port=47830 call get_track_graph -
```

After reviewing a result, enable session edits if you are using the chat or a controlled profile. Name the workspace and the target track, tab or deck. For media and exports, give a path inside the allowed folder above. Check [audio setup](doc:setup) if a successful action produces no audible result.

## Recover from a connection problem {#troubleshooting}
Verify the executable path, local port and matching token if the selected profile requires one. Close a stale client connection, reconnect, then request the current status before retrying edits. The bridge has no third-party Python dependency. Avoid sending logs or project paths to services you have not chosen to use.
