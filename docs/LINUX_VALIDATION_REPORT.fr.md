# Validation Linux — 27 novembre 2026

CyDaw **0.79.1** compile et fonctionne sur les deux VM VirtualBox disponibles.
Elles exécutent toutes deux **Ubuntu 24.04.5 LTS x86_64**, malgré leurs noms
différents : cette validation ne couvre donc pas deux distributions différentes.

| Machine | Application | Setup final | Interface du setup |
| --- | --- | --- | --- |
| cyinstaller-linux | Build GCC 13, lancement sur le bureau GNOME/XWayland | 13 contrôles réussis | Installation et maintenance avec captures |
| CyDSP-Linux-Validation-20261125 | Build GCC 13, rendu OpenGL sous Xvfb | 13 contrôles réussis | Installation et maintenance avec captures |

Les builds sont en Release, avec LTO désactivé pour cette validation. Les tests
audio utilisent des périphériques virtuels et les tests de modèles des fichiers
fictifs. Le rendu logiciel Mesa ne valide pas les pilotes GPU physiques.

## Livraison

Setup Linux complet :
`dist/cyinstaller/linux/v0.79.1-verified/CyDaw-0.79.1-linux-x64-setup.run`.

SHA-256 :
`31a602899bbe8e1b38571b2df77ada7e921121a9c41795d2f45778e2809b8028`.

Ce dossier contient aussi le payload, le moteur, le manifeste de mise à jour,
sa signature Ed25519, les empreintes et le websetup. Les métadonnées sont signées
avec la confiance CyDaw existante ; les exécutables n'ont pas de signature OS.
Le websetup n'a pas été validé contre une release publiée.

Le setup Windows existant reste séparé, dans
`dist/cyinstaller/v0.79.1-verified/`. Il n'a pas été régénéré lors de cette tâche.
Le code Windows courant a été recompilé et ses tests communs ont réussi.

## Changements

- `CMakeLists.txt`, `cmake/NativeDesktopResources.cmake`, `src/v2/Main.cpp`,
  `src/v2/ImGuiHostLinux.cpp` et les deux backends GLFW officiels d'ImGui : hôte
  Linux GLFW/X11/OpenGL 3.3 ; l'hôte Win32/Direct3D 11 reste sélectionné sur Windows.
  SIGTERM/SIGINT sont convertis en demandes normales de fermeture sur le thread
  UI, avec proposition d'enregistrement des changements.
- `src/v2/FFmpeg.cmake` : bibliothèques FFmpeg système via pkg-config sous Linux.
- `src/base/UrlLinux.cpp`, `src/base/Url.cpp` : HTTP/HTTPS libcurl avec lecture
  progressive et tampon borné ; les téléchargements de banques et de modèles
  privés disposent d'un vrai transport Linux.
- `src/base/FileDialog.cpp`, `src/base/File.cpp`, `src/base/Platform.cpp`,
  `include/cydaw/base/Platform.h` : sélecteurs Zenity hors du thread UI, ouverture
  des fichiers/URLs par le bureau et respect de XDG_DATA_HOME.
- `src/v2/ProjectFileAssociation.h`, `src/v2/ProjectFileAssociationLinux.cpp` :
  déclaration utilisateur du format projet ; les installations gérées délèguent
  leurs intégrations à CyInstaller.
- `src/v2/CyInstaller.cpp` : processus POSIX et moteurs sans suffixe `.exe`,
  confirmation du démarrage et suivi du relais qui survit à l'application.
- `.cyinstaller/cyinstaller.linux.json`, `.cyinstaller/assets/cydaw.png`,
  `tools/release_cyinstaller_linux.py` : setup Linux distinct, même identifiant
  `mrmybal.cydaw` et même clé publique. Le payload comprend aussi les catalogues
  et cartes d'usine, les polices, l'aide et les licences.
- `src/app/AudioTrackController.{h,cpp}`, `src/plugin_worker/NativePluginWorkerMain.cpp` :
  corrections C++ standard nécessaires à GCC, sans changement de traitement DSP.
- `cmake/CyAudioCore{,Linux}.cmake` : contournement GCC des types MIDI incomplets
  dans une unité générée du build ; aucun checkout partagé modifié.
- `cmake/CyDoc.cmake` : possibilité de réutiliser un export CyDoc complet,
  vérifié avant copie ; documentation de compilation mise à jour dans
  `docs/BUILD_MATRIX.md` et `docs/LINUX_VALIDATION.fr.md`.
- `tests/LinuxUrlProbe.cpp`, `tests/linux_url_check.py`,
  `tests/linux_installer_check.py` et les profils temporaires XDG des tests MCP
  et CyModelHub : contrôles Linux reproductibles.

## Dépendances utilisées

| Dépendance | Version / révision |
| --- | --- |
| CyUI | 1.3.0 / 10300, `1e9ed1f5fb6981fb54644184766c44a3cb93691e` |
| CyMCPSDK | 0.7.5, `35d2d4fd85982d3d0ba278594e85fa37f325b4f2` |
| CyModelHub | 0.1.3, `bda477b76f563fef6b02213fe630a87530399c9f` + modifications locales préexistantes figées dans le snapshot de test |
| CyAudioCore / CyDSP | Archives sources épinglées `8716ce6` / `c1d9a52` |
| ImGui / backend GLFW ajouté | `64944b4520b30772de8dbf0b37d0311746477a32`, même révision que le cœur embarqué |
| CyInstaller | Moteurs Linux portables 0.1.0 déjà présents dans la VM ; empreintes ci-dessous |

CyInstaller CLI : `691884872a3b020b8f3213281da89c3159e3256f0b6598b376f6e1d1098c185b`.
CyInstaller UI : `72a8985362313ef0e6ab905b5f74618246ed87afe5a5a5c8e7dd96034b2c5582`.
Le checkout source présent dans la VM est `fbd2cf9` avec modifications locales ;
les empreintes identifient les binaires effectivement distribués, sans prétendre
qu'ils proviennent d'un checkout propre de cette révision.

Les sources Windows et leurs dépendances ont été copiées dans des espaces de
test dédiés. Les checkouts partagés de CyUI, CyModelHub et du SDK n'ont pas été
modifiés. Les bibliothèques système requises sont détaillées dans le guide Linux
et dans `Runtime-dependencies.json` du payload.

## Tests et preuves

- **5 CTest réussis par VM** : base, CyUI/version, routes de l'aide, intégrité de
  l'aide et transport HTTP. Ce dernier couvre un flux de plus de 3 Mo, une
  redirection, une réponse sans longueur annoncée, les en-têtes et une erreur 404.
- **Suite MCP complète dans les deux VM** : annonce publique, probe SDK,
  Free sans jeton, profils Local controlled/Token only/Protected, droits HTTP,
  CLI, fournisseur et chat de test. Appels métier réels Studio, DJ, Cinema,
  Foundry et Workshop, dont décodage vidéo FFmpeg et export de projet de greffon.
- **10 cas CyModelHub réussis** dans la seconde VM : démarrage et connexion au
  service isolé, résolution et check d'un CLAP fictif, modèle absent, service
  indisponible, catalogue asynchrone, fichiers partagés conservés, installation
  concurrente rejointe via install/wait, maintien du service à la fermeture.
- **Effets DSP réussis** dans la première VM : compilation et traitement du
  catalogue, mesures de gain, délais, automatisation, chaîne et égalisation.
- **13 contrôles du setup final par VM** : dossier occupé protégé, installation
  native complète, empreintes, lancement et confirmation, rendu et édition réels,
  catalogue d'usine, relais suivi et survivant à la fermeture, réinstallation
  reconnue, désinstallation et conservation des données, assistant graphique et
  maintenance graphique. Les captures des pages ont été inspectées.
  SIGTERM conserve une session modifiée jusqu'à la décision utilisateur et ferme
  normalement une session enregistrée, avec code de sortie nul.
- **Windows** : recompilation finale et 5 tests communs réussis ; MCP et base
  rejoués après le dernier changement de compilation conditionnelle.

Preuves locales sous `build/linux-validation/` : archives
`vm-a-results-signals.tar.gz`, `vm-b-results-signals.tar.gz`, journaux Windows,
`source-provenance.json` et journaux de génération des releases. Les captures
du setup sont dans `results/installer-signals/{setup-ui,uninstall-ui}` des archives.

## Limites

Les dépendances système doivent être installées suivant le guide. Les autres
distributions/ABI FFmpeg, le backend Wayland natif, les pilotes GPU, les cartes
audio et MIDI physiques, ainsi que les greffons Windows via Wine ne sont pas
validés ici. CyMCPHub n'a pas été exécuté dans les invités Linux.

Le cycle de mise à jour/rollback **entre deux versions distinctes** de CyDaw
Linux n'a pas été exécuté ; le cycle démarrage/confirmation et la fenêtre de mise
à jour ont été testés. La distribution en ligne attend une publication explicite.
Aucun workflow GitHub, push ou publication n'a été déclenché.

Les installations de test ont été supprimées avec préservation des données
fictives vérifiée. Les VM sont restées allumées. La redirection SSH temporaire
et la copie temporaire de clé de test ont été retirées ; la clé éditeur n'a
résidé dans l'invité que dans un fichier tmpfs temporaire supprimé après signature.
