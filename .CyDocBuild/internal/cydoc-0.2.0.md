# CyDoc 0.2.0 integration record (private)

Upstream: `MrMybal/CyDoc`, main, commit
`9837f815cdaa67e3206f68e15d04f4700f040dbf`. The local checkout matched that
commit and had no tracked changes. Read the application's existing integration,
README, help route implementation and package tests, plus upstream `ai/README.md`,
`ai/UPDATE.md`, `ai/INTEGRATION.md`, `ai/AUTHORING.md`, package exports and installed
`dist/index.d.ts`, `dist/types.d.ts`, `dist/viewer.d.ts`. No application AGENTS.md
was present in the workspace or its ancestors. The shared CyDoc application
documentation method was also consulted.

## Dependency and integration

- Built a clean Git archive of the exact upstream commit inside this workspace's
  ignored cache. The existing upstream node_modules supplied build dependencies;
  all emitted output stayed here. `npm run build` succeeded, then `npm pack
  --ignore-scripts` produced the already-built archive. The upstream checkout was
  only read. `vendor/cydoc.json` records its SHA-256 and exact runtime build pins.
- Replaced the 0.1.0 archive with `cydoc-0.2.0-9837f81.tgz`. Consumer dependencies
  are installed in a revision-specific private cache. Three.js is not installed
  or exported. Only image and graph readers ship; static diagrams need no module.
- Kept the official reader and classic file bootstrap. The host adds its existing
  native route catalog, notices, inventory and legacy index redirect.
- Native help already used the correct entry and encoded file URLs. Kept its
  Ctrl+F1, Ctrl+Shift+F1 and bare F1 behavior. Updated README help destinations and
  included the new graph in the existing package contract check. CMake watches the
  preserved-address inventory as well as content and tooling.
- Export replacement now refuses extra files outside its previous inventory,
  protecting unrelated user content.

## Editorial changes

All 45 topics remain, with 90 complete localized pages. Preserved every prior
page, anchor, media ID and alias in `public-addresses.json`; validation enforces
this contract. Existing screenshots and SVG assets were retained. The bodies of
34 of the 42 authored topics per locale remain byte-equivalent after newline
normalization, including the user's prior library edits.

- Added explicit learning paths independently of parent/breadcrumb navigation.
  Grouped device creation, composition, instruments, and connections/assistance.
  Moved human assistant usage out of the developer API group. Public API pages
  still expose only documented contracts and small examples.
- Welcome now presents task-based routes and a first-sound tutorial. Recording,
  Workshop audition and audio rendering explain goals, prerequisites and expected
  results; recovery links accompany steps where useful.
- Troubleshooting begins with symptoms, then follows the signal from source to
  physical output. Added a local-manual recovery section, an accessible vertical
  diagram and its text explanation. Visual review prompted spacing improvement.
- Added a bilingual, non-executing graph of MIDI, audio and a level control, with
  translated node/port descriptions, text search and links to actual guides.
- Updated both READMEs, retained their native header tables and relocated the
  existing engine note beside source/build information. Kept installation and
  library changes already present before this task.
- Build instructions, this record and verification results stay outside human
  content. The generated `Documentation/DocAI.md` remains a separate sidecar.

## Local verification

- Official CyDoc check/export and Python integrity/translation/route validation.
- Offline regeneration with the prepared dependency cache.
- Four authoring checks; native reference validation of 168 types and 5,766
  bilingual parameter rows; eleven package fixture tests.
- Existing compiled Windows native help test: routes, aliases, precise media
  state, missing targets and encoded spaces/Unicode/#/% file URLs. Repeated
  against the extracted and installed manual.
- Real Chrome in headless mode, file://, network disabled: all 90 pages, both
  locales, tree, search, explicit anchors, language retention, learning paths,
  step results, PNG/SVG readers, graph text/exploration/links, diagram enlargement
  and focus restoration, browser history, themes and 390px layouts. No remote
  requests or browser errors. Screenshots and JSON evidence are in cache/qa-020.
- Complete manual ZIP extracted, integrity checked and installed with install.py;
  checksum saved alongside it. A managed-output fixture with an extra personal
  file was rejected without erasing or changing that file or the old reader.
- Local README file/help destinations checked; documentation diff whitespace
  check passed. The actual GitHub README rendering was not tested.

No desktop control, native shortcut interaction, physical touch/device testing,
GitHub Actions, commit, push or publication was performed. The existing online
manual and released application packages are unchanged. Generated documentation
and its ZIP are local outputs; only the documentation and reader integration were
edited. This record must not become a human manual page.
