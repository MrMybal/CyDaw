---
id: import-export
title: Save, import and render deliverables
description: Save projects, import material and render audio.
order: 32
kind: guide
previous: mixing
next:
section: Manual / Compose and edit
parent: studio
revision: b3c3b8a59e65f9d9
---

## Overview {#overview}

Save preserves editable session structure. Export renders audio or creates a distributable device/plugin. Import translates another format and can lose unsupported state. Keep original projects and source media until the destination has been checked.


~~~image
{"id": "figure-startup", "src": "assets/startup-en.svg", "alt": "Save editable work before rendering or generating another format.", "title": "Save editable work before rendering or generating another format.", "controls": "minimal"}
~~~

*Save editable work before rendering or generating another format.*


## Session and media {#save}
Save Studio projects under a useful name and keep their source/edits folders. Foundry/Cinema sessions have their own documents and processing state; DJ recording is a rendered performance. A reusable .cydawdevice stores a device graph, not the complete song. Check missing-media reports on reopening before deleting a working source directory. Copying only an executable or project JSON is not a media backup.

## Import other projects {#import}
File > Import project opens a new session and reports unsupported/missing items. Supported readers include Live .als, Bitwig .bwproject, Reaper .rpp, FL Studio .flp, Ardour, LMMS, Zrythm, DAWproject and AAF; MIDI plus neighbouring audio files is a fallback. Studio One .song is approximate; use a supported interchange export where possible. Imported native instruments can become CyDAW equivalents; this does not guarantee their original timbre. External plugins may become missing-plugin placeholders. Automation, sends, folder hierarchies and mixer FX vary by reader: read the report and compare against a rendered reference.

## Render and verify {#render}

**Goal:** produce an audio file and check the deliverable. **Before you start:** save the project, resolve missing media and listen to the mix.

~~~steps
{
  "items": [
    {
      "title": "Define the render",
      "body": "Choose mix/stems, range, destination, rate and available format/bit depth. Include a deliberate delay/reverb tail.",
      "result": "The range includes the intended start, end and effect tails."
    },
    {
      "title": "Render",
      "body": "Start rendering to the chosen destination. A master limiter cannot repair clipped source files.",
      "result": "An audio file is written; the editable project remains available."
    },
    {
      "title": "Check the file",
      "body": "Reimport or play the result in another player. Check start, end, silence, channel order and loudness.",
      "result": "The file delivers the intended range and channels without an unintended cutoff."
    }
  ]
}
~~~

A render is written as WAV (16, 24 or 32-bit floating point), FLAC or AIFF (16 or 24 bits), or Ogg Vorbis (lossy), from 44.1 to 192 kHz. At 16 bits, a very faint noise (dither) keeps quiet sounds free of steps. For a CD or a 44.1 kHz release, choose that rate here rather than convert the file afterwards.

Plugin builds need their full bundle and resources; graph transfer needs a compatible schema and external media. Cross-compilation does not validate runtime behavior. See [format export](doc:plugin-formats), [Foundry](doc:foundry#saving), [Cinema](doc:cinema#delivery) and [licences](doc:licenses).
