# Matrice de build desktop

CyDAW possède des presets distincts afin que l’activation d’un backend optionnel
ne change jamais silencieusement le contenu d’un autre paquet.

| Preset | Plateforme | Backends demandés |
|---|---|---|
| `desktop-windows-wasapi` | Windows x64 | WASAPI partagé, exclusif et faible latence |
| `desktop-windows-asio` | Windows x64 | WASAPI + ASIO |
| `desktop-linux` | Linux x64 | ALSA + JACK si ses en-têtes sont présents |
| `desktop-macos` | macOS | CoreAudio + JACK si ses en-têtes sont présents |

Exemple :

```text
cmake --preset desktop-windows-asio
cmake --build --preset desktop-windows-asio
ctest --preset desktop-windows-asio
```

`CYDAW_ENABLE_JACK=ON` déclenche maintenant une détection de `jack/jack.h`. Si
les en-têtes ne sont pas installés, la configuration continue avec JACK désactivé
et imprime un diagnostic explicite. `JACK_ROOT` ou `JACK_SDK_DIR` peut pointer
vers un SDK non installé dans un emplacement standard. La bibliothèque JACK reste
chargée dynamiquement par JUCE au lancement.

Sous Windows, `CYDAW_ENABLE_ASIO=ON` utilise les en-têtes ASIO distribués avec
JUCE. Le binaire résultant dépend de leurs conditions de licence ; le choix de la
licence CyDAW/JUCE/ASIO doit être finalisé avant toute redistribution publique.

## Formats de plug-ins

VST3 est toujours activé dans les builds desktop. Le support VST2 legacy reste
strictement optionnel et ne télécharge ni ne redistribue son SDK historique :

```text
cmake --preset desktop-windows-wasapi \
  -DCYDAW_ENABLE_VST2=ON \
  -DCYDAW_VST2_SDK_PATH=X:/SDK/licensed-vst2
```

La configuration s'arrête avec un diagnostic explicite si `aeffect.h` et
`aeffectx.h` sont absents. Lorsque le SDK est disponible, CMake ajoute un plug-in
VST2 de référence et une seconde exécution des tests IPC. Consultez
`docs/VST2_BUILD.md` avant de distribuer un tel paquet.

## Sonde matérielle

Chaque paquet desktop contient `CyDAWAudioProbe`. Sans argument, elle imprime un
rapport JSON des types audio, périphériques audio et ports MIDI détectés. Elle
peut aussi valider un pilote sans laisser le device ouvert :

```text
CyDAWAudioProbe --require-type ASIO --require-device "ASIO Fireface USB" \
  --open-type ASIO --open-device "ASIO Fireface USB" \
  --sample-rate 48000 --block-size 64
```

Le rapport donne la fréquence et la taille de buffer réellement acceptées ainsi
que les latences d’entrée/sortie annoncées par le pilote.

## Worker VST Windows dans le paquet Linux

Le preset Linux peut embarquer un worker Windows construit séparément :

```text
cmake --preset desktop-linux \
  -DCYDAW_WINDOWS_PLUGIN_WORKER=/path/to/CyDAWPluginWorker.exe
```

Le fichier est installé dans `windows-bridge/`. Sans ce fichier, les wrappers
yabridge restent utilisables et conservent l'isolation par instance. Consultez
`docs/LINUX_WINDOWS_VST.md` pour Wine, WINELOADER et UMU/Proton.

## Validation native automatisée

`.github/workflows/native-desktop.yml` construit l'application, le worker et les
tests sous Windows 2022 et Ubuntu 24.04 à chaque poussée sur `main` et à chaque
demande de fusion, puis exécute toute la suite CTest : tests C++ et scripts
Python qui pilotent une session `--silent`, sans carte son
(`CYDAW_TEST_VIRTUAL_AUDIO=1`), sous Xvfb pour Linux. Un script auquel il manque
un paquet Python, une banque ou une fixture rend le code 77 : CTest l'indique
« Skipped ». L'optimisation à l'édition de liens est coupée ; la publication
l'active. Une poussée plus récente remplace la vérification en cours. À la main
(`include_unix`), le worker Windows est ajouté au paquet Linux
(`windows-bridge/`), et macOS compile et teste les bibliothèques, le worker et
la sonde. Les actions sont désignées par leur commit.

## Symboles, protections et vérificateurs

| Option CMake | Effet |
| --- | --- |
| `CYDAW_RELEASE_SYMBOLS` (ON) | PDB des programmes livrés dans `<build>/symbols/<configuration>` (Linux : fichiers `.debug`). Ils ne sont jamais empaquetés : conservez-les avec chaque version, ils traduisent les rapports de plantage. |
| `CYDAW_HARDENING` (ON) | `/guard:cf`, `/CETCOMPAT` et `/sdl` ; Linux : relro, `now`, protection de pile, `_FORTIFY_SOURCE`. Le moteur audio n'est pas concerné : ses boucles tournent à chaque échantillon. |
| `CYDAW_SANITIZE=address` | Tout est construit avec AddressSanitizer (preset `sanitize`). |
| `CYDAW_FUZZ` | Programmes libFuzzer des lecteurs JSON, MIDI, SFZ et des projets importés (preset `fuzz`, `tests/fuzz`). Sans elle, les tests `cydaw_*_corpus_tests` rejouent le corpus et quelques milliers de copies altérées. |

L'application est CyDAW 2 (`CYDAW_BUILD_V2`) : Win32/Direct3D 11 sous Windows,
GLFW/X11/OpenGL 3.3 sous Linux. Le preset macOS construit les bibliothèques,
le worker, la sonde audio et leurs tests ; son hôte graphique reste à porter.
Voir [la validation et le setup Linux](LINUX_VALIDATION.fr.md) pour les
dépendances Ubuntu et les deux manifestes CyInstaller distincts.


## CyDAW V2 Alpha releases on GitHub

The manually dispatched `CyDAW V2 Alpha` workflow (`.github/workflows/v2-alpha.yml`)
compiles the Dear ImGui V2 application on a Windows 2022 GitHub-hosted runner. It
provisions the pinned shared LGPL FFmpeg SDK and a static libcurl, builds Release with
LTO, runs native tests, and packages the application with its worker, codecs,
fonts, controllers, translations, factory maps and notices. It does not package
the retired desktop interface or claim a Linux/macOS V2 build.

`CYDAW_ENABLE_LTO=ON` covers the optimised configurations of the application, its
worker, CyDAW's own static libraries and the audio engine's (CyAudioCore, CyDSP).
CyDSP's AVX2 and AVX-512 files stay out of it: they are chosen at run time and must
not be inlined into code every processor runs. Sanitizer builds ignore the option.

Dispatch on main with an Alpha tag such as `v2-0.78.0-alpha.1` matching the CMake
version. The publish job uses the workflow's short-lived `GITHUB_TOKEN` with
`contents: write`. It checks local and uploaded SHA-256 digests, then publishes a
pre-release explicitly named Alpha. Stable releases are never replaced. An
existing tag pointing to another commit is refused; increment the Alpha number.

Local-only example projects, unfinished sound models and sample recordings are
not part of a clean Git checkout. The package contains available tracked factory
maps; sample banks are downloaded from CyDAW's sound-bank settings. WASAPI is
enabled; ASIO and VST2 are not enabled by this release workflow.


## Interface modulaire CyUI

CyDAW V2 et les fenêtres des plugins utilisent désormais une révision épinglée de
CyUI, avec les cibles de modules explicites et la cible Dear ImGui existante.
Les workers et le moteur DSP restent indépendants de cette bibliothèque UI.
Voir [CYUI_MIGRATION.md](CYUI_MIGRATION.md) pour les modules, dépendances,
exports natifs, vérifications et fonctionnalités avancées conservées côté CyDAW.

The pinned Windows FFmpeg SDK is mirrored in the versioned
[build dependency release](https://github.com/MrMybal/CyDaw/releases/tag/build-deps-ffmpeg-46d899d7),
with matching source, licence texts, build configuration and SHA-256 checksums.
`third_party/ffmpeg-sdk.json` retains the original upstream URL and unchanged
checksums; CI does not depend on retention of rolling upstream autobuilds.

## Bilingual offline manual

CyDAW2 builds its local CyDoc export with Python 3.11+, Node.js 22+ and npm.
The CyDoc package is pinned and checksum-verified from the authenticated Git import;
cached generation can run offline. CMake copies the complete help tree beside
the executable and includes it in installation. Windows ZIP packaging validates
the exported resources before archiving. Runtime reading uses the default browser
and file:// only; there is no Node.js, WebView or HTTP-server requirement.
See [CyDoc integration](../.CyDocBuild/README.md) and [../.CyDocBuild/README.md](../.CyDocBuild/README.md).
