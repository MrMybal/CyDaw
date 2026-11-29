---
id: library
title: Sound library and factory banks
description: Find sounds, install sound banks and manage favourites.
order: 30
kind: guide
previous: welcome
next: resynthesis
section: Manual / Instruments and effects
parent: devices
revision: 56f3698116858b84
---

## Overview {#overview}

Browser brings together personal folders and installed factory banks. Samples, Instruments and Devices are different searches. Adding a folder indexes files; it does not necessarily copy them into a project. Bank download folders, sample caches and original sources have different lifetimes.


~~~image
{"id": "figure-studio", "src": "assets/studio-en.png", "alt": "Use Browser and the full library to choose the correct destination for a sound.", "title": "Use Browser and the full library to choose the correct destination for a sound.", "controls": "minimal"}
~~~

*Use Browser and the full library to choose the correct destination for a sound.*


## Search and classify {#search}
Add source folders from the folder menu. Filter family, category, instrument, bank and text; sort columns and mark favourites. Background analysis prepares duration, levels, waveform, tempo/key where relevant and caches unchanged files. An incomplete scan does not prove files have disappeared. User-assigned categories take precedence over automatic name/folder classification.

Audition a result, then drag it to the intended audio clip, sampler, deck or Foundry/Cinema location. A recording placed in an audio lane is not the same as a pitched single-sample instrument. Instrument sample notes may use metadata rather than full-track tempo detection.

## Banks and optional semantic search {#banks}
Options > Sound banks shows available/downloaded banks and their licence/source information. Download needed banks before choosing factory sample instruments. A displayed instrument map without its media cannot sound. Keep downloaded archives/caches separate from files used by an existing project.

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
