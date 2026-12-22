---
id: setup
title: Audio, MIDI and first launch
description: Choose audio outputs, buffer size and MIDI inputs.
section: Manual / Start here
parent: welcome
order: 1
kind: guide
previous: welcome
next: workspace
revision: ce1161f08b6a882c
---

## Overview {#overview}

Run the matching setup, or extract the complete portable archive before launching CyDaw. Keep DLLs, fonts, documentation and the worker beside it. Start with Windows Audio/WASAPI. ASIO is available in Windows packages built with that backend and its SDK; the available driver list depends on the build. A moving meter does not prove that the selected hardware channels reach the speakers.


~~~image
{"id": "figure-signal-flow", "src": "assets/signal-flow-en.svg", "alt": "Check the entire output path.", "title": "Check the entire output path.", "controls": "minimal"}
~~~

*Check the entire output path.*


## CyInstaller installation and updates {#updates}

Choose the distribution that matches your use:

| Distribution | Installation and updates | User data |
| --- | --- | --- |
| Windows setup or Linux .run | Run the offline setup. **Help > Check for updates** calls this installation’s `_cyinstall` engine. | Existing Windows AppData or Linux XDG locations and personal documents stay in place. |
| Ubuntu .deb | Install the downloaded local package with APT. CyInstaller checks/downloads its next .deb and delegates installation to APT. No publisher APT repository is added. | Normal per-user XDG locations, outside `/opt/mrmybal.cydaw`. |
| Managed portable ZIP | Extract the complete archive to a writable folder. Run CyDaw or the included **CyInstallerUpdate** helper. This copy updates directly through its own `_cyinstall` engine. | `UserData/config`, `data`, `cache`, `logs` and `Documents` inside this copy; keep the whole folder when moving it. |

**Choose a location.** Windows setup proposes `%LOCALAPPDATA%/Programs/CyDaw` for the current user, or `Program Files/CyDaw` for a machine installation. Linux .run proposes `~/.local/opt/CyDaw`, or `/opt/CyDaw` for the machine. You may choose another empty folder, with the permissions required by that scope; Program Files is not mandatory. A native .deb uses APT's fixed `/opt/mrmybal.cydaw` location instead.

**An existing installation stays where it is.** Correcting the proposed folder name does not move a managed copy already in `CyDaw-CyInstaller`; updates continue in its recorded location. If you want another location: close CyDaw, back up settings, projects and source media, then uninstall using this copy's CyInstaller while keeping configuration and data. Reinstall with the trusted setup into an empty destination, using the same user/machine scope, and check your settings and projects before removing any backup. Do not rename a managed installation folder, edit receipts/registry entries or add a suffix to get around an occupied folder. Moving a complete managed portable folder remains supported.

Updates use the configured public **MrMybal/CyDaw** repository over HTTPS and verify SHA-256. This GitHub mode has **no cryptographic publisher signature**. A failed check or altered file is rejected; it does not become an “up to date” result. Cached/offline results are identified.

Opening **Help > Check for updates**, then **Open CyInstaller**, leaves the session running. **Later** leaves it usable. Accepting an update requests normal closure: save your work or cancel closure. CyInstaller applies it and relaunches CyDaw with `--cy-updated-from`. Startup is confirmed after interface/data initialization; repeated unconfirmed starts offer the available rollback. Portable updates and rollback preserve this copy’s declared UserData folders and do not change another copy. Keep project source media available too.

**Older copies:** the previous public Alpha archives used global settings and had no managed portable updater. Keep those settings/projects backed up; the new portable starts with its own local settings and does not silently move the old profile. Local 0.79.1 Ed25519 test installations refuse a normal transition to unsigned GitHub metadata. Close the app, back up data, uninstall the old managed test copy while keeping configuration/data, then use the trusted new setup in an empty folder. Existing data paths stay unchanged. Do not delete or rewrite `_cyinstall` receipts to bypass this policy.

## Device, rate and buffer {#device}
In Options > Audio settings choose the driver type, device, sample rate and buffer. Enable the output pair connected to the monitors. On multichannel hardware, outputs 1/2 may differ from the pair selected in its hardware mixer. Play a known signal quietly and check track, master, selected output and hardware monitor in that order.

A smaller buffer reduces monitoring latency but raises scheduling pressure. Increase it if playback crackles or overload counters rise. Keep the device rate compatible with the session and other applications using a shared driver. Installing an ASIO driver alone does not add that backend to the distributed WASAPI build.

**Dropouts** counts the blocks computed too late since the start: if it rises during playback, choose a larger buffer. **Render tracks on several cores** spreads independent tracks over the processor; the sound is the same, the switch is only there to compare or to leave cores free.

Takes are placed under what was heard: the latency the interface reports and that of the effects are removed automatically. If an interface reports its own wrong, set **Recording offset**: a positive value moves takes earlier. To find it, connect an output to an input, record a click and compare the two.

If the interface is unplugged, playback stops, the take in progress is kept and CyDAW takes the interface back as soon as it returns.

## MIDI and monitoring {#midi}
In Options > Controllers and inputs > Detected hardware, enable the intended MIDI input, select an instrument track and play. An audio track needs a source or recording input; a MIDI clip needs an instrument to turn notes into audio. Arm the intended track and verify input and monitoring before recording. Ctrl+K switches the computer keyboard's note-playing function; octave, velocity and key preview are in the Musical keyboard tab of the same controller window.

## Storage and portability {#storage}
Options > Locations lists caches, devices, presets, banks, exports and mode-specific sessions. Use this panel to change managed folders. Large banks can live on a data drive; build caches and source samples serve different purposes. Keep a saved project and all audio it references when moving work.

If setup looks correct but nothing is audible, follow [troubleshooting](doc:troubleshooting#silence). Continue with [the workspace](doc:workspace) and [recording](doc:studio#recording).

## Display frame rate {#display-frame-rate}

In **Options > Frame rate**, choose **30, 60 or 120 FPS**. The default is **60 FPS**. The choice takes effect immediately and is saved for the next launch. It limits animated interface updates in every mode, including detached panels; it does not change the audio sample rate or buffer. The interface drops to 12 FPS at rest. Complex projects may render below the selected maximum.
