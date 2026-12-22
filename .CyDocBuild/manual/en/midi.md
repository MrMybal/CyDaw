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
revision: d5d387c1cf3b661a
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

## Transform and reuse {#transform}
In the arrangement, a clip with **Loop** on that is longer than its loop plays it again until the clip ends, as it is drawn: drag its right edge to add turns. Cut in the middle of a turn, it keeps the same notes, written out.

Duplicate clips for variations, then edit their notes. Note processings humanise, strum, adjust duration or add echoes in an undoable application. Arpège, Accords, Gamme and Écho de notes instead transform incoming MIDI before the instrument; they differ from offline edits rewriting stored notes.

Continue with [synths](doc:synths), [note processings](doc:processing#midi) and [automation](doc:automation).
