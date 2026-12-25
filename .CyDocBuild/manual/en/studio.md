---
id: studio
title: Studio: arrange and record
description: Build a song with audio and MIDI tracks.
section: Manual / Compose and edit
order: 3
kind: guide
previous: workspace
next: midi
revision: 21904a6bacbc419f
---

## Overview {#overview}

Arrangement builds a song on a shared musical timeline. Audio tracks play recordings, MIDI tracks play instruments and buses collect other tracks. A device chain, fader, outputs and automation belong to a track, not the current clip. Launcher uses the same tracks.


~~~image
{"id": "figure-studio", "src": "assets/studio-en.png", "alt": "An original note phrase and an audio clip in Arrangement.", "title": "An original note phrase and an audio clip in Arrangement.", "controls": "minimal"}
~~~

*An original note phrase and an audio clip in Arrangement.*


## Add tracks and clips {#clips}
Use the plus/Track menu or drag files from Browser or the file manager. An audio file dropped on an audio lane becomes a clip at that time. A sound used on a MIDI track becomes a sampler source instead. Double-click an empty MIDI lane to create a note clip; double-click a clip to open Editor.

Drag a clip to move it in time or to a compatible track. Its edges trim it, and nothing is lost. Split at the playhead with S (audio and MIDI clips), copy, cut and paste with Ctrl+C, X and V, duplicate with Ctrl+D and delete a selection with Delete. Ctrl+Z takes Studio actions back in the order they were done, a removed track included. Use short fades at audio joins. Reverse reverses time; polarity inversion changes waveform sign and is a separate operation.

## Edges, loop and content of a clip {#window}
A clip, audio or MIDI, is a window on its content. Move an edge in and the music past it is hidden; move it out and it is back. The left edge keeps the music in its place in the song.

| Gesture | Effect |
| --- | --- |
| Drag an edge | Trim or extend. Past the content: silence, or the loop when it is on. |
| Lower part of the right edge | Repeat the clip: its loop turns on and plays up to the edge. |
| End of the first turn, lower half | Length of the loop. |
| Alt + drag an edge | Stretch the clip to that point. |
| Ctrl + drag the clip | Slide the content under the edges, which do not move. |
| Top corners | Fade in and fade out of an audio clip. |
| Ctrl+Shift+J | Consolidate: one clip without a loop that sounds the same. |

The loop can be anywhere in the clip: what comes before it plays once, then it turns until the end. The Inspector has the same settings as numbers: start, length, offset, loop start and loop length. The Editor shows what the edges hide dimmed. An audio clip with several takes has to be flattened before it can be repeated. Projects made before this version keep their sound.

## Record {#recording}

**Goal:** produce a recorded clip you can play back. **Before you start:** [configure the input](doc:setup#midi), choose a compatible track and load an instrument for notes.

~~~steps
{
  "items": [
    {
      "title": "Prepare",
      "body": "Choose the input and destination track; arm that track.",
      "result": "The intended track is armed and receives signal.",
      "troubleshooting": "Check input, instrument and monitoring. Avoid double monitoring through hardware and software."
    },
    {
      "title": "Record",
      "body": "Place the playhead, set a loop if needed, then start recording and perform.",
      "result": "The take is captured on the armed track.",
      "troubleshooting": "If nothing arrives, check the input before retrying in a copy of the project."
    },
    {
      "title": "Listen back",
      "body": "Stop and inspect the clip, then play it. Repeated audio passes can become takes to select in Takes.",
      "result": "The clip reproduces the performance. Keep original recordings with the project.",
      "troubleshooting": "Follow [no sound](doc:troubleshooting#silence) if the clip exists but is silent."
    }
  ]
}
~~~

## Finish an arrangement {#song}
Set tempo and signature before aligning beat-based material. Use meaningful names and colours. Add automation where values must follow project time and route related tracks through a bus. Save editable versions before structural changes. Check the master and effect tails before rendering.

Continue with [MIDI](doc:midi), [audio](doc:audio), [Launcher](doc:launcher) and [export](doc:import-export).
