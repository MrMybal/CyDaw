# Local CyDaw releases

Build and test locally; do not dispatch GitHub Actions. The permanent identity is
`mrmybal.cydaw`. Keep Windows AppData, Linux XDG and existing user documents in
place. Managed portable copies use `UserData/` in their own application root.

Keep `app.name: CyDaw`, both default parents and `allow_custom_dir: true`.
The final directory is `{app.name}`, never a packaging suffix. Windows setup and
Linux .run allow another empty directory with the chosen scope's permissions;
APT's native `.deb` root remains `/opt/mrmybal.cydaw`. Shortcuts and uninstall
display names use the product name. New defaults never relocate existing managed
installations. A requested relocation requires backup, supported uninstall keeping
configuration/data and trusted reinstall into an empty root with the same scope.
Do not rename managed folders, fabricate receipts/registry entries or work around
occupied roots with another suffix. Complete portable moves remain supported.

For a packaging-only correction, verify and extract the published payloads,
replace affected documentation, and regenerate with the pinned engines at the
same application version. Compare all three native executable hashes on each
platform before/after; do not rebuild the application. Replace all affected
assets together with the common manifest, update metadata and SHA256SUMS.

Both manifests explicitly set `signing.mode: github`. No key generation, `--key`,
signing workflow or external verifier is involved. HTTPS and SHA-256 establish
consistency with the configured `MrMybal/CyDaw` release repository; this is not an
independent publisher signature. Never embed a publishing/download credential.

`engine.json` pins the official CyInstaller release, source revision and SHA-256
of each platform archive. Download through the publisher's authenticated tools
when necessary, verify the official SHA256SUMS and GitHub asset digests, then pass
the unchanged archive to the release script. Packaging verifies extracted engine
and UI bytes against that archive before execution.

For Windows, place the matching release-build VC143 CRT DLLs from Visual
Studio's licensed Redist directory beside the executable before packaging.
The release helper requires the main runtime DLLs and adds the Microsoft notice;
portable copies then work without running a global prerequisite installer.

```powershell
python tools/release_cyinstaller.py --engine BUILD_TOOLS/cyinstall.exe --engine-archive BUILD_TOOLS/cyinstall-win-x64.zip --engine-source ../CyInstaller --build-dir build/assistant/CyDAW2_artefacts/Release --output dist/cyinstaller/v0.79.2/windows
```

On native Ubuntu 24.04 x64, use `tools/release_cyinstaller_linux.py` with the
corresponding Linux engine/archive, source notices, build directory and output.
It produces `.run`, `.deb`, an autonomous portable, its portable update payload,
the installed payload, engine, manifest, update.json and checksums. No publisher
APT repository is configured; the engine applies the verified local `.deb` with
APT. Keep both platforms in the same GitHub release; merge their `assets` maps,
use one byte-identical cross-platform manifest, and recompute the common SHA256SUMS.

For subsequent releases, `--previous` must be a GitHub-mode manifest with the same
application identity and platform contract. Never pass an old Ed25519 preparation
as an ordinary trust downgrade. The signed 0.79.1 packages were local validation
outputs, not public releases. A local signed installation must retain its guard:
back up data, uninstall while keeping configuration/data, then use a trusted new
setup in an empty directory. The new installer establishes the explicitly chosen
policy; do not edit installed receipts or fall back after a verification failure.

Before publishing, test actual setups and portable archives in isolated engine
sandboxes: normal closure/save, relaunch argument, startup/confirm, update,
tampering, retained data and rollback. Exercise two portable copies and folder
moves. `.deb` installation tests use an isolated machine target, never a user's
existing application. Store reports in the ignored release build directory.

Use CyberAlien's existing Git identity and noreply address, without an AI
co-author. Scan source, outgoing Git history and extracted distribution contents
with Gitleaks. Inspect all repository workflow triggers, temporarily disable only
the relevant initially active workflows when needed, and restore that exact state
after publication and deletion of authorized obsolete releases. Use `[skip ci]`
on compatible commit events. Preserve Git history and trust-control documents.
