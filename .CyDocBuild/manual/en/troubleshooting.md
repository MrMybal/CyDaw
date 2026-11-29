---
id: troubleshooting
title: Troubleshooting and current limits
description: Resolve silence, missing media and common workflow problems.
section: Manual / Reference
order: 33
kind: guide
previous: welcome
next:
revision: 71f478f183cc3a82
---

## Overview {#overview}

Start with the smallest reproducible session and change one thing at a time. Keep an untouched copy before moving media, updating plugins or clearing caches. The fact that a UI control moves does not establish that audio reaches the intended hardware.


| Symptom | First check | Remedy and expected result |
| --- | --- | --- |
| No sound | [Source, meters and output](doc:troubleshooting#silence) | A known source becomes audible on the intended output pair. |
| Crackles | [Buffer and load](doc:troubleshooting#performance) | The same passage plays without dropouts after adjustment. |
| Missing file or bank | [Media and dependencies](doc:troubleshooting#files) | The reopened project finds its sources. |
| Tools drift apart | [Protocol and target](doc:troubleshooting#sync) | Transports follow the chosen timing reference. |
| Blank manual or missing figure | [Local manual](doc:troubleshooting#manual) | Both languages, images and search work offline. |

~~~image
{"id": "figure-signal-flow", "src": "assets/signal-flow-en.svg", "alt": "Follow the complete signal path when diagnosing silence.", "title": "Follow the complete signal path when diagnosing silence.", "controls": "minimal"}
~~~

*Follow the complete signal path when diagnosing silence.*


## No sound or wrong destination {#silence}


~~~diagram
{
  "type": "flow",
  "title": "Where does the signal stop?",
  "description": "Follow meters from track to master, then check the physical output. Fix the first stage without signal before continuing.",
  "nodes": [
    {
      "id": "source",
      "label": "Source playing",
      "x": 20,
      "y": 10
    },
    {
      "id": "track",
      "label": "Track meter",
      "x": 20,
      "y": 150
    },
    {
      "id": "master",
      "label": "Master meter",
      "x": 20,
      "y": 290
    },
    {
      "id": "hardware",
      "label": "Device and physical output",
      "x": 20,
      "y": 430
    }
  ],
  "edges": [
    {
      "from": "source",
      "to": "track",
      "label": "Clip / instrument"
    },
    {
      "from": "track",
      "to": "master",
      "label": "Routing / gain"
    },
    {
      "from": "master",
      "to": "hardware",
      "label": "Driver / pair"
    }
  ]
}
~~~

~~~steps
{
  "items": [
    {
      "title": "Isolate the source",
      "body": "Play a known audio file on a clean track without effects. Check that transport plays the intended source: Arrangement/Launcher, deck, Foundry/Cinema document or simulator.",
      "result": "The track meter responds during playback.",
      "troubleshooting": "If it does not, check the clip and transport. MIDI needs an instrument, notes within its playable range and nonzero velocities."
    },
    {
      "title": "Follow the meters",
      "body": "Follow track → bus/session → common master. Check faders, mute/solo, DJ crossfader assignment and graph output. Bypass suspect processing.",
      "result": "Signal reaches the master without clipping.",
      "troubleshooting": "Stop at the first silent stage; check wiring, channels, gain and any sidechain input."
    },
    {
      "title": "Check the hardware",
      "body": "In audio settings, confirm the device and enabled output pair, then check its hardware mixer and headphone route.",
      "result": "The master signal is audible quietly on the intended output.",
      "troubleshooting": "If the master moves without sound, check the physical pair, hardware level and driver before changing notes."
    },
    {
      "title": "Reintroduce the chain",
      "body": "Restore effects and routes one at a time, then save the correction.",
      "result": "The source remains audible after each addition.",
      "troubleshooting": "If sound disappears, return to the last addition and check its input, gain and dry/wet mix."
    }
  ]
}
~~~

## Crackles, slow interaction or heavy sessions {#performance}
Raise the buffer and compare a minimal project. Reduce needless voices, unison, long releases, oversampling, active heavy effects or simultaneous deck loads. Wait for background analysis. Test a suspect plugin alone; its isolation process and editor may still use CPU/memory. Do not confuse an idle low UI frame rate with audio dropouts. Keep system/device driver changes separate from project changes so you can identify the cause.

## Missing media, codecs or companion {#files}
Extract the complete package with DLLs and resource folders. Restore referenced audio/edits/banks or inspect missing-media reports. In Cinema, unsupported/corrupt video or absent codec DLLs can prevent decoding; try a known supported file and read the decoder error. A picture may be outside its timeline range even with a valid decoder.

For semantic search or sound analysis, verify the configured Python executable and installed optional dependencies. Ordinary sound search and synthesis do not require the analysis companion. Keep a compiler/toolchain and source tree available for plugin/custom-component builds; the runtime executable alone is not the development SDK.

## Sync, plugins and reporting {#sync}
Match protocol, direction, endpoint, target, frame rate and offset on both applications. Link is phase/tempo, not absolute film location. Transport sync does not transmit audio or sample-lock independent devices. For plugins, keep complete bundles/resources, inspect scanner/worker/build diagnostics and test a fresh instance.

When reporting a bug include CyDAW version, Windows/audio backend, rate/buffer, mode, exact steps, expected/actual result and a small shareable example. Include logs or a screenshot only after checking their personal paths/content. State whether it reproduces without external plugins. Known Alpha export/host limitations and the unresolved JSFX tempo check are listed in [plugin formats](doc:plugin-formats#limits).

See [setup](doc:setup), [media](doc:import-export) and [synchronisation](doc:sync).

## The manual does not open correctly {#manual}

Open **Help > User manual** or **Ctrl+F1**. If the reader is blank or a figure is missing, restore the complete **Documentation** folder matching the installed build beside the executable. Keep **Documentation.html** and **DocData** together, then reopen the manual. No server is required.

If a search finds nothing, clear the query and language/content filters, then try a simple term. Switching language on a known section should retain its topic and anchor. If notes or bookmarks disappear, check browser storage rules and back up data through **My space**; another copy of the manual may use a different storage location.

**Expected result:** a page and its image display in each language; search opens a section and the help button reopens the local reader.
