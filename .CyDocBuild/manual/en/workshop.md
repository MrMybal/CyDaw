---
id: workshop
title: Plugin workshop: from graph to device
description: Turn a processing graph into a reusable plugin.
order: 25
kind: guide
previous: welcome
next: graphs
section: Manual / Create devices
revision: e619099495f2e526
---

## Overview {#overview}

Open Plugin workshop from the top switch, View menu or F7. It is an authoring workspace separate from Studio. Create a new effect/instrument or open an existing graph device with its pencil. A track-linked device can be auditioned while editing; a library file is not automatically the same instance as every track that uses it.


~~~image
{"id": "figure-workshop", "src": "assets/workshop-en.png", "alt": "A compressor graph in Plugin workshop.", "title": "A compressor graph in Plugin workshop.", "controls": "minimal"}
~~~

*A compressor graph in Plugin workshop.*


~~~image
{"id": "figure-graph-export", "src": "assets/graph-export-en.svg", "alt": "Publication, interface and presets precede native compilation.", "title": "Publication, interface and presets precede native compilation.", "controls": "minimal"}
~~~

*Publication, interface and presets precede native compilation.*


## Start and audition {#start}

**Goal:** hear a minimal signal path before designing the interface. **Before you start:** configure audio output and keep track/master levels low. A gain effect lets you check the path without a sample bank.

~~~steps
{
  "items": [
    {
      "title": "Choose the role",
      "body": "Create an effect to process audio; choose instrument to turn MIDI notes into audio.",
      "result": "The selected role matches the source you will test.",
      "troubleshooting": "See the [learning signal path](doc:graphs#signal-example) to distinguish notes, audio and values."
    },
    {
      "title": "Connect the minimum",
      "body": "For an effect, wire audio input → gain → audio output. For an instrument, wire MIDI → instrument → audio output.",
      "result": "Each output reaches a compatible input; gain is nonzero.",
      "troubleshooting": "Inspect port types and channel counts; verify the output before adding modules."
    },
    {
      "title": "Listen and compare",
      "body": "Use a test source, pattern or simulator keyboard as appropriate. Test on a track links changes to a compatible track; None detaches that link.",
      "result": "The effect passes its source or the instrument sounds; note-off and bypass behave as intended.",
      "troubleshooting": "Compare against the path without the effect and follow [silence diagnosis](doc:troubleshooting#silence). A library file and track instances remain separate objects."
    }
  ]
}
~~~

## Define the product {#product}
Set name, author/vendor, category, description and stable plugin identity. Choose typed E/S and only the parameters the user/host should see. Make initial values musically useful. Create programs for meaningful variations and test loading them. Arrange both full-window and module-card surfaces; a bare graph with published values is not yet a designed instrument interface.

## Save and verify {#save}
Save the device in My devices for reuse. Export CyDAW writes an editable .cydawdevice snapshot including used module definitions, interfaces, custom source and preset banks. It lists external audio instead of copying every sample bank. Opening the file on another CyDAW needs compatible schema and media; compiling C++ there needs that machine's compiler.

Run export verification before building. Resolve listed unsupported nodes, boundaries or parameter adapters. Native compilation uses the chosen source tree/toolchains and cached builds; deleting the cache forces preparation again. Build selected targets sequentially and inspect each result, then validate it in an actual host.

See [graph design](doc:graphs), [interface design](doc:interface-design) and [format/platform export](doc:plugin-formats).
