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
revision: 31f4957bf0bd3992
---

## Overview {#overview}

Graph shows how audio, notes and control values travel through a device. Stable node, port and parameter identities let the same setting serve a knob, automation, modulation and host publication. Adding a visible socket, publishing a host parameter and drawing a control are separate decisions.


~~~image
{"id": "figure-graph", "src": "assets/graph-en.png", "alt": "Graph view of a native instrument and its typed connections.", "title": "Graph view of a native instrument and its typed connections.", "controls": "minimal"}
~~~

*Graph view of a native instrument and its typed connections.*


## Build and navigate {#editing}
Add nodes from the tree, Tab/search or a double-click. Connect output to input of the correct type: the wire is caught by the nearest socket that takes it, and one dropped on a card finds its socket. An input holds a single cable: a new one replaces it. Audio, MIDI, Value, Trigger, Transport and Analysis carry different data; inspect channel count and control meaning, not only socket colour. A sound drawn to a control socket is given the node that converts it. Delete mistaken connections rather than piling compensating routes on top.

| Gesture | Result |
| --- | --- |
| Drop a cable in empty space | Search among the nodes that take it; the one picked is connected. |
| Drag a card onto a cable | It goes in there. |
| Right click a cable | Insert a node, listen there, straighten or cut it. |
| Drag a cable / double-click it | Bend it through a point / add a point; double-click a point to remove it. |
| Drag a connected input | Take the end of its cable back. |
| Ctrl+drag a socket / Alt+click | Move all its cables / cut them. |
| Shift+Del | Delete the card and keep the link. |
| Ctrl+C, X, V, D | Copy, cut, paste (into another graph too), duplicate. |
| Shift+W, S, A, D / Q | Align top, bottom, left, right / straighten cables. |
| C | Comment around the cards picked; dragging its title takes them along. |
| B / S / F2 | Switch the card off / hear it alone / rename it. |
| Ctrl+F | Find a card by its name, its kind, a setting, a comment or the name of a cable. |
| P | Keep the signal of the socket or cable pointed at in view. |
| N | Tell a cable by a name, without a line. |
| A | Tidy the cards picked, or all of them, along the signal. |
| Ctrl+Shift+G | Make the cards picked a function. |

The keyboard button of the graph's bar lists all these gestures. Each is undone in one step with Ctrl+Z.

Pan/zoom the canvas, frame content and arrange the cards picked, or the whole graph, with A. Selection Details follows the node. Enter a nested graph with its open action and use breadcrumb/back or Escape to return. Ctrl+G groups selected cards into a device; inspect the boundary ports this creates.

The search (Tab) works from the keyboard alone: the nodes that fit the cable in hand and those you use most come first, the arrows walk the tree, initials are enough ("mr" for Map Range), Enter places the node. In Ctrl+F, Enter goes to the next card found, Escape back to where you were, and the cross stays.

## Read a graph {#reading}
The colour of a header is the family of its card; the shape and colour of a socket are its kind of signal: a round one for audio (a ring for stereo), a square one for MIDI, a diamond for a value, a triangle for transport. Small operations (add, multiply, clamp…) are compact cards that show their sign.

An input with nothing in it shows the value it takes: drag it or click it to type another one. When a cable is pointed at, or a card picked, the cables that have to do with it come forward and the others step back.

A card that nothing arrives at says so just above it, as does one that leads nowhere; in an unfinished chain, only the card it starts or stops at says it. Neither is an error.

A long cable can be told by a name (N): the name is written at both ends and no line crosses the graph. Double-click a name to go to its other end.

## See a signal {#probes}
While the graph plays, rest the pointer on a socket or a cable: a sound shows its level and its wave, a value its figure and its last seconds, MIDI its last notes. P keeps that reading in view beside the socket; drag it where it is clear, press P again or its cross to remove it. Probes are kept with the device and make no difference to the sound.

Inside an instrument, a card computed separately for each note has no single signal to show: the probe says so. Read it after the voices are mixed.

## Functions {#functions}
A function is a group of cards kept under a name, used wherever it is wanted, every use being the same cards. Pick the cards and press Ctrl+Shift+G. The function is kept in the library and listed under Functions in the node search, for any graph and any project.

Double-click a function to open it in place; the trail at the top, or Escape, goes back. A band tells how many uses will change with it. **Make this one its own** cuts the one you opened from the others: it keeps its cards and no longer follows. The I/O tab names what the function takes and gives, adds sockets and puts them in order.

A project holds its own copy of the functions it uses: it opens and sounds the same whatever the library has become. When the two differ, choose between **Update the library** and **Take the library's**.

## Edit while it plays {#live}
The graph can be changed without stopping the sound. A cable added, cut or moved fades over 20 ms; whatever did not change carries on, with its echoes, envelopes and held notes. If a change leaves the graph impossible to play, the sound from before goes on: the card at fault is outlined in red and the bar says why. A card outlined in orange is not an error, but nothing reaches the output any more.

The level shows on the cable under the pointer and on those of the cards picked. Hear alone (S) lets one card's sound out; an export always holds the whole graph.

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
