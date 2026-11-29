# CyDaw 0.79.2 on Linux

This Alpha targets **Ubuntu 24.04 x64**, an X11/XWayland session and OpenGL 3.3.
Audio/video libraries remain system-provided.

## Installation

- **.deb**: `sudo apt install ./CyDaw-0.79.2-linux-x64.deb`. APT manages dependencies and installs into `/opt/mrmybal.cydaw`.
- **.run**: `chmod +x CyDaw-0.79.2-linux-x64-setup.run`, then launch that file and choose an empty destination.
- **Portable**: extract the complete `CyDaw-0.79.2-linux-x64-portable.zip` into a writable folder and launch `CyDaw`.

No publisher APT repository is added. For `.run` and portable copies, required libraries are listed in `Runtime-dependencies.json`. If needed, install desktop helpers with `sudo apt install zenity xdg-utils pkexec`.

The `.run` proposes `~/.local/opt/CyDaw` for the current user or `/opt/CyDaw` for a machine installation. Another empty directory may be chosen with the required permissions. APT's native `.deb` location remains fixed. Existing managed copies, including `CyDaw-CyInstaller`, stay at their recorded path. To relocate one, back up settings/projects/media, close the app, uninstall while keeping configuration/data, then reinstall into an empty destination with the same scope. Never rename its folder or rewrite receipts. The corrected packages reuse the validated 0.79.2 application binaries.

## Data and updates

Installed copies retain existing user settings and documents. Portable settings, banks, caches and creations stay in `UserData/`. Close CyDaw before moving the entire folder.

**Help → Check for updates** uses this copy’s engine in `_cyinstall/`. CyInstaller 0.1.0 explicitly uses **GitHub mode**: HTTPS and SHA-256, without an independent publisher signature or signing key. A `.deb` update lets APT install the verified local package; system changes require administrator rights.

Save work before accepting an update. CyDaw confirms startup after relaunch. Rollback is offered when a valid recovery point is available. Do not edit `_cyinstall` receipts.

Earlier **locally signed 0.79.1 preparations** require explicit migration: back up data, uninstall while keeping settings/data, then use the new trusted setup in an empty directory. Do not attempt an ordinary update to a weaker policy.

## Help and limits

**Ctrl+F1** opens the included English/French manual at `Documentation/Documentation.html`, without a server or network connection. Start with audio/MIDI setup, then use troubleshooting.

Actual packages and updates are checked on Ubuntu 24.04 WSL, using Xvfb for display tests. Physical audio/MIDI devices, real GPU drivers, other distributions and Windows plugins through Wine require their own validation.

Building and packaging are documented separately in the [developer guide](https://github.com/MrMybal/CyDaw/blob/main/.cyinstaller/README.md). The [0.79.1 report](https://github.com/MrMybal/CyDaw/blob/main/docs/LINUX_VALIDATION_REPORT.fr.md) remains historical evidence.
