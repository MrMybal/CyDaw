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
revision: 9e5d75dba6273f95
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
The same lanes hold what a clip sends its instrument beside its notes: modulation (CC 1), expression (CC 11), sustain pedal (CC 64), any other CC, pitch bend and aftertouch. Click a lane's name, then pick one under **MIDI controllers, sent to the instrument**. Double-click adds a point; the pencil beside **Automation** draws freehand, with Shift in steps on the grid. A pedal is only down or up.

Recording keeps the wheel, the pedals and the bend you play, as curves of a few points; MIDI files are read and written with them. A plug-in or a hardware synth does with a controller what it has planned for it. In CyDAW's instruments CC 11 is the loudness, unless the sound itself uses it; the others act through the sound or a modulator that reads them.

## Transform and reuse {#transform}
In the arrangement, a clip with **Loop** on that is longer than its loop plays it again until the clip ends, as it is drawn: drag the lower part of its right edge to add turns. Notes outside its edges stay there, dimmed in the piano roll, and are not played. See [edges and loop of a clip](doc:studio#window).

Duplicate clips for variations, then edit their notes. Note processings humanise, strum, adjust duration or add echoes in an undoable application. Arpège, Accords, Gamme and Écho de notes instead transform incoming MIDI before the instrument; they differ from offline edits rewriting stored notes.

Continue with [synths](doc:synths), [note processings](doc:processing#midi) and [automation](doc:automation).
