---
id: midi
title: Notes and MIDI expression
description: Edit notes, velocity and per-note expression.
section: Manual / Compose and edit
parent: studio
order: 5
kind: guide
previous: studio
next: audio
revision: 8e7a555b0807dae0
---

## Overview {#overview}

A MIDI clip stores note events; the track instrument turns them into sound. Open Editor for the piano roll: time is horizontal and pitch vertical. Velocity, controllers and per-note expressions depend on the chosen instrument, so audition through the actual sound.


~~~image
{"id": "figure-midi", "src": "assets/midi-en.png", "alt": "A phrase opened in the note editor.", "title": "A phrase opened in the note editor.", "controls": "minimal"}
~~~

*A phrase opened in the note editor.*


## Draw and edit notes {#notes}
Double-click adds/removes a note; right-click erases. Select notes before mouse or arrow moves. Drag note edges for duration and choose a grid for rhythm. Alt can suspend snapping during a gesture. Q quantises to the chosen grid: compare before/after rather than assuming every note belongs exactly on a beat. Velocity shapes individual accents; track volume changes the whole phrase.

## Playability and expression {#expression}
Set sensible polyphony. Poly permits overlaps; Mono and Legato change held-note interaction and glide. Draw pitch/gain expression per note for individual bends or dynamics. Sustain and release affect what continues after note-off. Ctrl+K toggles computer-keyboard notes; its octave may put notes outside a sampler's mapped range. A MIDI keyboard sounds the same whatever its channel; an MPE controller, which gives each note one, keeps its bends note by note.

## Automation of a clip {#clip-automation}
**Automation** above the piano roll opens lanes under the velocities: volume, pan or any setting of the track's devices, one lane each. Their curves belong to the clip: they follow its beats and its loop, go with it when it is moved or copied, and work in the Launcher too. Outside the clip, the setting takes its own value or the track's automation again. See [curves](doc:automation#clip-lanes).

## Controllers of a clip {#clip-controllers}
Choose **Automation** above the piano roll. Click a lane name and open **MIDI controllers, sent to the instrument**. Select a controller (CC 0–119), pitch bend or channel pressure. The instrument decides how to respond. In CyDAW instruments, expression (CC 11) controls loudness unless the sound already uses it.

**Try a sustain pedal.** Choose CC 64. Double-click to add a high point just before a note ends and a low point one beat later. Play the clip with a piano sound. The note should ring until the second point. Pedal lanes hold each value until the next point. To draw a continuous curve, choose modulation (CC 1) and use the pencil beside **Automation**. Hold Shift to draw steps on the grid.

Recording captures the movements along with the notes. When you overdub, moving a controller replaces only that part of its curve. Undo restores the take’s notes and curves together. Starting playback midway through the clip picks up the values at that position. MIDI file import and export include these curves.

## Transform and reuse {#transform}
In the arrangement, a clip with **Loop** on that is longer than its loop plays it again until the clip ends, as it is drawn: drag the lower part of its right edge to add turns. Notes outside its edges stay there, dimmed in the piano roll, and are not played. See [edges and loop of a clip](doc:studio#window).

Duplicate clips for variations, then edit their notes. Note processings humanise, strum, adjust duration or add echoes in an undoable application. Arpège, Accords, Gamme and Écho de notes instead transform incoming MIDI before the instrument; they differ from offline edits rewriting stored notes.

Continue with [synths](doc:synths), [note processings](doc:processing#midi) and [automation](doc:automation).
