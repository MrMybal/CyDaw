# CyDAW documentation workspace

This private authoring workspace uses CyDoc 0.2.0 at revision
9837f815cdaa67e3206f68e15d04f4700f040dbf (main), built from a clean source snapshot
and vendored as a SHA-256-verified local npm archive. It is not a reader page.
The package is not taken from the npm registry. Its bundled `ai/README.md`,
`ai/UPDATE.md`, `ai/INTEGRATION.md` and `ai/AUTHORING.md` are the upstream guides.

## Generate and validate

Requirements: Python 3.11 and Node.js 22/npm. From the application root:

~~~sh
python .CyDocBuild/tools/build.py
python .CyDocBuild/tools/validate.py --root Documentation
python .CyDocBuild/tools/build.py --offline
python tests/cydoc_prepare_check.py
python .CyDocBuild/capture/check_reference.py --check
~~~

The first run installs pinned public build dependencies in .CyDocBuild/cache.
No Three.js is installed. The image reader serves existing PNG/SVG figures; the
graph reader serves the bilingual signal-path example. Static `diagram` blocks
compile to accessible SVG with a text explanation and need no extra module.
CyDoc's official check command compiles and writes the whole reader. The host
adds only native routes, notices, integrity metadata and a legacy index redirect;
it does not replace or patch the official reader. Documentation.html is the actual
entry. DocData contains runtime resources. DocAI.md is an AI-only sidecar.

## Authoring

Edit manual/en and manual/fr together. Keep IDs, explicit anchors and media IDs
shared; use parent IDs and section paths for navigation. Provide useful translated
descriptions and media captions. English is original/default; French is complete.
Use `previous`/`next` for a deliberate learning path independently of the tree;
an empty value ends that direction. Keep both locales' paths identical. Give a
tutorial its goal, prerequisites, steps, expected results and recovery links.
Use `kind: guide` for illustrated explanations and reserve API pages for public
contracts. Assistant usage is a human guide; agent instructions are not.
After reviewing a paired change, update revision/sourceRevision to the SHA256
prefix (16 characters) of the English body after frontmatter. The validator rejects
stale English fingerprints and mismatched translation revisions.
`internal/public-addresses.json` freezes the pre-0.2.0 page/anchor/media addresses
and aliases. Export validation rejects their removal, stale translations and
unexpected modules. Add new destinations without regenerating that baseline.

Public API pages are extracted with the public cydoc/extract API from explicit
bilingual comments in three allowlisted headers. api/en and api/fr supply concise
public declarations and usage examples. No implementation listings, source trees,
AI instructions or internal reports enter the reader. Keep work notes in internal.
Original technical repository documents remain outside reader inputs; relevant
user workflows are covered by the bilingual manual. Old technical/source-page
addresses have aliases to the appropriate current topic or public contract.

The registry snapshot in internal/registry.json supports the native parameter
reference. capture/check_reference.py checks every native type, numeric parameter
and typed port against the authored reference. Capture tools are private authoring
aids; they never ship with the application. Existing screenshots and bilingual SVG
figures were preserved. Native module names and engine keys retain their exact
application spelling in both languages.

## Integration and distribution

CMake generates a validated Documentation directory and installs it beside the
executable. Help > User manual (Ctrl+F1), contextual help (Ctrl+Shift+F1), and ? use
Documentation/Documentation.html; bare F1 continues to select Studio Arrangement.
Never ship .CyDocBuild. The builder refuses to erase files absent from the previous
export inventory. Generate a clean staging export, validate it, then install the
complete tree. The package contract tests verify the complete generated
tree and reject missing reader resources or figures.

The compatibility index keeps older root URLs with their query and fragment.
Generation, packaging and verification are local; they require no GitHub Actions.
For headless browser checks, run `node tests/cydoc_browser_check.mjs --help`.
The test opens the real export through `file://` with networking disabled and
checks desktop/narrow layouts, both locales, search, paths, diagrams and media.
`tests/HelpDocumentationTests.cpp` checks native routes, aliases and URL encoding
without desktop control. Native shortcut interaction is a separate optional test
in `tests/v2_help_check.py`; do not describe it as tested merely from a build.
