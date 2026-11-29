---
id: graphs
title: Graphs, typed ports and exposed values
description: Connect typed ports and expose values as device controls.
parent: workshop
order: 24
kind: guide
previous: workshop
next: interface-design
section: Manual / Create devices
revision: b27d3c38e31b8282
---

## Overview {#overview}

Graph shows how audio, notes and control values travel through a device. Stable node, port and parameter identities let the same setting serve a knob, automation, modulation and host publication. Adding a visible socket, publishing a host parameter and drawing a control are separate decisions.


~~~image
{"id": "figure-graph", "src": "assets/graph-en.png", "alt": "Graph view of a native instrument and its typed connections.", "title": "Graph view of a native instrument and its typed connections.", "controls": "minimal"}
~~~

*Graph view of a native instrument and its typed connections.*


## Build and navigate {#editing}
Add nodes from the tree, Tab/search or a double-click. Compatible-node search can open when a cable is released in empty space. Connect output to input of the correct type. Audio, MIDI, Value, Trigger, Transport and Analysis carry different data; inspect channel count and control meaning, not only socket colour. Use explicit conversion nodes where required. Delete mistaken connections rather than piling compensating routes on top.

Pan/zoom the canvas, frame content and arrange selected structures using the graph tools. Selection Details follows the node. Enter a nested graph with its open action and use breadcrumb/back or Escape to return. Ctrl+G groups selected cards into a device; inspect the boundary ports this creates.

## Create a graph interface {#exposure}
In Details, Expose controls whether a parameter/port is presented on the device boundary. Add your own typed graph inputs/outputs in E/S; name and categorise them rather than exposing every internal value. Create Input promotes a value to a typed external input and connects it. Create Variable creates a named local constant preserving value, unit and range. Disconnect an occupied input before promoting it.

A socket can exist in CyDAW without being a plugin host parameter. Choose Panel/host visibility separately and bind the designed control to the correct published ID. Changing displayed names should not change stable identities on which saved automation depends.

## Save, presets and boundaries {#presets}
Save a reusable device under its name/category. Programs capture current parameter values under a preset name; replace/rename/reorder/delete deliberately. Nested devices can have their own preset bank. The track's live values and a reusable definition's defaults are different scopes; check a fresh instance as well as the one already open.

Validation checks wiring, data kinds and export support. A compiling graph is not proof of useful sound: test silence, note-off, bypass and tail behaviour. A graph with multiple control consumers or unsupported boundaries may run in CyDAW yet need an export adapter.

See [workshop](doc:workshop), [interface design](doc:interface-design) and [native node reference](doc:reference-nodes).

## Follow a signal path {#signal-example}

Simplified learning example: MIDI → instrument → audio → gain → output. The level branch carries a value. It explains connection types; it does not load or play a device in CyDaw.

Select a node to read its role and open the related guide. **Text view** lists ports and connections and lets you find a node. Enable **Explore graph** to pan/zoom; arrows pan, +/− zoom, Home fits and Escape leaves exploration. Enlargement stays inside the manual window.

~~~graph
{
  "id": "example-signal-chain",
  "title": "From notes to sound",
  "controls": "minimal",
  "nodes": [
    {
      "id": "note-source",
      "title": "MIDI notes",
      "description": "The clip supplies notes, velocities and note-offs; no audio.",
      "x": 0,
      "y": 0,
      "inputs": [],
      "outputs": [
        {
          "id": "midi",
          "label": "MIDI",
          "type": "data"
        }
      ],
      "link": "doc:midi"
    },
    {
      "id": "instrument",
      "title": "Instrument",
      "description": "Turns notes into audio. Check its preset and playable range.",
      "x": 310,
      "y": 0,
      "inputs": [
        {
          "id": "midi",
          "label": "MIDI",
          "type": "data"
        }
      ],
      "outputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        }
      ],
      "link": "doc:synths"
    },
    {
      "id": "gain",
      "title": "Gain",
      "description": "Receives audio and a level value; zero gain can silence the chain.",
      "x": 620,
      "y": 0,
      "inputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        },
        {
          "id": "amount",
          "label": "Value",
          "type": "float"
        }
      ],
      "outputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        }
      ],
      "link": "doc:mixing"
    },
    {
      "id": "output",
      "title": "Output",
      "description": "Sends audio through the remaining routing to the selected hardware output.",
      "x": 930,
      "y": 0,
      "inputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        }
      ],
      "outputs": [],
      "link": "doc:setup#device"
    },
    {
      "id": "level",
      "title": "Level control",
      "description": "Supplies a control value, not notes or an audio signal.",
      "x": 310,
      "y": 200,
      "inputs": [],
      "outputs": [
        {
          "id": "value",
          "label": "Value",
          "type": "float"
        }
      ],
      "link": "doc:graphs#exposure"
    }
  ],
  "links": [
    {
      "from": [
        "note-source",
        "midi"
      ],
      "to": [
        "instrument",
        "midi"
      ]
    },
    {
      "from": [
        "instrument",
        "audio"
      ],
      "to": [
        "gain",
        "audio"
      ]
    },
    {
      "from": [
        "gain",
        "audio"
      ],
      "to": [
        "output",
        "audio"
      ]
    },
    {
      "from": [
        "level",
        "value"
      ],
      "to": [
        "gain",
        "amount"
      ]
    }
  ]
}
~~~

**Check in your device:** each output reaches a compatible input; gain is nonzero; audio output is connected. If notes arrive without audio, check the instrument before hardware routing. See [no sound](doc:troubleshooting#silence).
