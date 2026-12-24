---
id: library
title: Sound library and factory banks
description: Find, hear and load sounds, instruments, presets, effects and sound models.
order: 30
kind: guide
previous: welcome
next: resynthesis
section: Manual / Instruments and effects
parent: devices
revision: a744770de9c56c8e
---

## Overview {#overview}

One library holds everything that can be browsed: sounds, instruments, presets, effects, sound models, template projects and the sound banks. It has three shapes with the same content and the same gestures. F9 opens it large; the Browser at the right of the Studio is the same library, narrow; the plus buttons, the pads and the containers open a small list reduced to what can go there. The large window and the Browser share the place, the search and the choice, so moving from one to the other loses nothing.

The tree on the left says where you are: Favourites, Recent, Everything, then each kind with its categories and counts, and what is on the disk (banks and your folders). The list is in the middle. The pane on the right describes the chosen thing: a preview, its category, origin, author, licence and state, and a button that says exactly what loading will do.

Adding a folder indexes files; it does not necessarily copy them into a project. Bank download folders, sample caches and original sources have different lifetimes.


~~~image
{"id": "figure-studio", "src": "assets/studio-en.png", "alt": "Use Browser and the full library to choose the correct destination for a sound.", "title": "Use Browser and the full library to choose the correct destination for a sound.", "controls": "minimal"}
~~~

*Use Browser and the full library to choose the correct destination for a sound.*


## Search and classify {#search}
The search field looks in the place shown. From Everything it searches every kind at once and groups the answers; See all opens one group. The buttons above the list add filters, several values at a time: origin, instrument, type, key, tempo and length for sounds, origin or device elsewhere. Installed only hides what is still to be downloaded. When nothing matches, one button clears the search and the filters. The star marks a favourite of any kind.

Add a folder of sounds at the bottom of the tree. Background analysis prepares duration, levels, waveform, tempo/key where relevant and caches unchanged files. An incomplete scan does not prove files have disappeared. User-assigned categories take precedence over automatic name/folder classification.

## Hear, then load {#listen}
A click chooses and plays: a sound as it is, or at the project tempo when it is a loop; an instrument, a preset or a sound model through a short phrase, a note or a chord; an effect on a test sound or on the last sound heard. The project, its undo history and the transport are left alone. External plug-ins, template projects and sets of instruments are heard once loaded. The arrows walk through the list. Listen on click can be switched off at the bottom.

A double click, or Enter, loads where the line at the bottom says. On an instrument track, an instrument takes the place of the current one and the effects and clips stay; On a new track is the second button. Right click for every possible action, or drag the element to a track, its devices, a launcher slot or a pad. A sound can also go to an audio clip, a sampler, a deck or a Foundry/Cinema location. A recording placed in an audio lane is not the same as a pitched single-sample instrument. Instrument sample notes may use metadata rather than full-track tempo detection.

## Banks and optional semantic search {#banks}
Sound banks, in the tree or in Options, lists the banks with their author, licence, source, size and state, and downloads or removes one. An element that is not installed shows the size to fetch in the list; its licence is shown beside the button, and nothing is downloaded without a click. A displayed instrument map without its media cannot sound. Keep downloaded archives/caches separate from files used by an existing project.

Optional semantic search uses an audio/text model through the Python companion for descriptions and similar-sound results. Here CLAP means the audio-language model, not the CLAP plugin format. Without it, normal name/category searches still work. Install the model/dependencies through the relevant settings and inspect download/licence information; search quality depends on the model and indexed sounds.

In Options > Semantic sound search, refresh the **CyModelHub shared catalogue** or
search by name, repository or file. Use a compatible entry; CyDaw checks the exact
CLAP revision, format, architecture, required files, sizes and hashes before
loading its shared directory. Other model families can be listed but are not
loaded by the CLAP engine.

Install [CyModelHub from its official setup](https://github.com/MrMybal/CyModelHub/releases/latest)
if the service is unavailable. The client finds and starts it on demand. An
optional CyModelHubService executable path is saved with the existing search
settings; an empty field also allows `CYMODELHUB_SERVICE`. Model acquisition goes
through the Hub and joins an installation already in progress. “From a folder”
registers that directory in place without copying it. Licence acceptance remains
required where indicated.

Shared weights are read-only and must remain available for other applications.
CyDaw leaves the service running on exit and does not remove shared files.
Existing private CyDaw installations remain usable. Python, PyTorch and
Transformers are still installed separately through the companion settings.

## Keep media available {#media}
Moving or deleting a source folder can break projects/devices that reference it. Preserve files or relink as supported, then reopen the project to verify. Factory banks keep their own licences; a graph export may list external files rather than include them. Before redistributing samples or plugin resources, consult their delivered source notices.

See [sampler](doc:sampler), [sound recreation](doc:resynthesis) and [file portability](doc:import-export).
