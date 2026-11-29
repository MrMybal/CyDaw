---
id: welcome
title: Welcome and first project
description: Make your first sound and choose a workspace.
section: Manual / Start here
order: 0
kind: guide
previous:
next: setup
revision: abd578f1081c4540
---

## Overview {#overview}

CyDAW combines a music studio, DJ mixer, multitrack sound editor, sound-to-picture workspace, processing editor and plugin workshop. This offline manual describes the shipped V2 interface. English is the default manual language; choose Français above to read the same topics while keeping your place. This does not change the application's language.


~~~image
{"id": "figure-startup", "src": "assets/startup-en.svg", "alt": "From audio setup to a saved and rendered project.", "title": "From audio setup to a saved and rendered project.", "controls": "minimal"}
~~~

*From audio setup to a saved and rendered project.*


## Choose a learning path {#learning-paths}

Start from the result you need. **Previous/Next** links follow the topic’s learning path; the breadcrumb shows its place in the topic tree.

| Your goal | Suggested path |
| --- | --- |
| Make a first song | [Setup](doc:setup) → [Workspace](doc:workspace) → [Studio](doc:studio) → [Render audio](doc:import-export#render) |
| Choose or design a sound | [Devices](doc:devices) → [Synths](doc:synths) or [Sampler](doc:sampler) → [Effects](doc:studio-effects) |
| Perform or edit in another mode | [DJ mix](doc:dj), [Foundry](doc:foundry), [Cinema](doc:cinema) or [Processings](doc:processing) |
| Create a reusable device | [Plugin workshop](doc:workshop) → [Graphs](doc:graphs) → [Interface](doc:interface-design) → [Formats and export](doc:plugin-formats) |
| Connect tools or use the assistant | [Controllers](doc:controllers) → [Sync](doc:sync) → [Assistant and MCP](doc:mcp) |
| Resolve a specific problem | [Troubleshooting by symptom](doc:troubleshooting), with [shortcuts](doc:shortcuts) and the [glossary](doc:glossary) for reference |

## Read, search and navigate {#reading}
Open Help > User manual or press Ctrl+F1. CyDAW opens the installed CyDoc reader as a local file in your default browser. Keep the complete Documentation folder beside the executable; reading needs no server, CDN or Internet connection.

Use the topic tree, page outline and global search at the top (Ctrl+K). Search covers prose, code and symbols; use the content/language filters and optional typo tolerance. French accents are optional. The language selector retains the page and common section IDs. The complete manual is available in English and French.

Browser Back/Forward and CyDoc's reading tools keep navigation and reading positions. My space stores bookmarks, recent pages and private notes locally; Resume reading returns to a saved position. Export personal data to back it up. Browser storage policy can limit persistence. Contextual help opens the requested page or section; use Resume reading in My space to return to saved reading.

Images use minimal controls: focus or hover to show them, enlarge inside the same documentation window, zoom with the wheel or buttons, drag to pan and double-click to reset. Escape reduces an enlarged image. Touch controls remain visible and support pan/pinch. Use browser text zoom and the theme menu for comfortable reading. The browser owns these keys; the DAW's project and transport are separate.


Search results can lead directly to the matching section. Compiled diagrams offer **Enlarge diagram** and a text explanation. In the [learning graph](doc:graphs#signal-example), the wheel scrolls the page; **Explore graph** enables panning and zooming. Its text view also lets you find a node and open its documentation. These examples illustrate signal paths without changing your project.

## Make your first sound {#first-project}

**Goal:** create and hear a MIDI phrase, then save the editable project. **Before you start:** launch CyDaw, connect an audio output and keep the volume low. A native synthesizer needs no downloaded sample bank.

~~~steps
{
  "items": [
    {
      "title": "Choose the output",
      "body": "In **Options > Audio settings**, select the device and channels connected to your speakers.",
      "result": "The intended device and output pair are selected.",
      "troubleshooting": "If unsure, follow [device, rate and buffer](doc:setup#device)."
    },
    {
      "title": "Create a sound source",
      "body": "In Studio, create a MIDI track and load **Opale** on it.",
      "result": "The track has an instrument in its Devices chain.",
      "troubleshooting": "A note clip without an instrument is silent; see [devices](doc:devices)."
    },
    {
      "title": "Write and listen",
      "body": "Double-click empty space on the MIDI lane, open the clip, draw a few notes and press **Space**.",
      "result": "The playhead moves, meters respond and the phrase is audible.",
      "troubleshooting": "If meters move without sound, follow [silence diagnosis](doc:troubleshooting#silence). Also check that transport is playing Arrangement."
    },
    {
      "title": "Save, then deliver",
      "body": "Stop playback and use **Ctrl+S**. To produce an audio file, continue with [rendering](doc:import-export#render).",
      "result": "The saved project retains tracks, notes and settings. Rendering produces a separate audio file.",
      "troubleshooting": "Reopen the project to verify the save; retain its external media with it."
    }
  ]
}
~~~

## Choose your workspace {#modes}
| Mode | Purpose |
| --- | --- |
| [Studio](doc:studio) | Arrange tracks or launch clips and scenes. |
| [DJ mix](doc:dj) | Blend complete tracks on two or four decks. |
| [Foundry](doc:foundry) | Cut, repair and assemble sound files. |
| [Cinema](doc:cinema) | Place sound against frames, with optional video. |
| [Processings](doc:processing) | Design and audition reusable audio or note operations. |
| [Plugin workshop](doc:workshop) | Build graphs and designed VST3, CLAP or LV2 interfaces. |

Each mode owns an editing context. Check the active mode before Save, Undo or transport keys. Native module panels keep English labels even in the French interface; both manual languages describe the same controls.

Continue with [audio setup](doc:setup), [the workspace](doc:workspace) or [Studio](doc:studio).
