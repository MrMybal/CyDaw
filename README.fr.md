<table width="100%">
  <tr>
    <td width="300" align="left" valign="top">
      <a href="https://mrmybal.github.io/CyDaw/?lang=fr">Présentation</a><br>
      <a href="https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/welcome">Manuel</a><br>
      <a href="https://github.com/MrMybal/CyDaw">GitHub</a><br><br>
      <sub>README</sub><br>
      <a href="README.md">English</a> · <a href="README.fr.md">Français</a>
    </td>
    <td width="400" align="center" valign="middle">
      <a href="https://mrmybal.github.io/CyDaw/?lang=fr"><img src="resources/branding/cydaw-logo-512.png" alt="CyDaw" width="128"></a>
    </td>
    <td width="300" align="right" valign="top">
      <p><sub>Licence de l’application</sub><br><a href="LICENSE"><strong>AGPL-3.0</strong></a></p>
      <p><sub>Version</sub><br><a href="VERSION.fr.md"><strong>0.79.5 · Alpha</strong></a><br><strong>ALPHA</strong></p>
      <p><a href="https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-win-x64-setup.exe"><strong>Télécharger</strong></a><br><sub>Windows x64 · setup hors ligne</sub></p>
    </td>
  </tr>
</table>

<h1 align="center">CyDaw</h1>

**CyDaw** est une station audionumérique open source pour les musiciens, sound designers et créateurs audio. Composez et arrangez un morceau, jouez un set DJ, montez des enregistrements, travaillez à l’image ou créez vos propres instruments et effets.

> **ALPHA · 0.79.5**
>
> Version expérimentale Windows/Linux x64 destinée aux essais et aux retours. Consultez les [notes de version et les limites connues](VERSION.fr.md).

Enregistrez la pédale de sustain ou dessinez un pitch bend dans un clip MIDI. Les courbes suivent les notes quand vous copiez le clip, le jouez en boucle ou l’exportez en MIDI. [Essayer les couloirs de contrôleurs](.CyDocBuild/manual/fr/midi.md).

[![Studio CyDaw avec arrangement MIDI, instruments et effets natifs](docs/images/cydaw-studio.png)](docs/images/cydaw-studio.png)

## À propos de CyDaw

### Un projet, plusieurs façons de travailler

| Espace | Ce que vous pouvez faire |
| --- | --- |
| **Studio** | Arranger audio et MIDI, lancer clips/scènes, éditer les notes et automatiser le mix. |
| **Mix DJ** | Jouer sur deux ou quatre platines avec hot cues, boucles, synchronisation, EQ, effets, crossfader et préécoute au casque. |
| **Fonderie** | Découper et assembler des prises, régler gains/fondus, inverser, étirer, traiter et exporter de l’audio multipiste. |
| **Cinéma** | Caler les sons sur les images ; organiser des sous-pistes audio/MIDI éditables dans des conteneurs de bus et mixer la bande son. |
| **Traitements** | Réutiliser des étapes de traitement audio/MIDI, écouter avant/après et appliquer le résultat aux clips. |
| **Atelier Plugin** | Concevoir des graphes de modules, publier réglages/presets, dessiner les interfaces et exporter des périphériques ou plugins natifs. |

[![Mix DJ avec deux platines, formes d’onde et mixeur central](.CyDocBuild/assets/dj-fr.png)](.CyDocBuild/assets/dj-fr.png)

### Instruments, effets et modulation

Commencez par la synthèse native : **Prisme**, **Ambre**, **Colosse**, **Mosaïque**, **Nébuleuse**, **Opale**, **Quartz**, **Saphir**, **Onyx**, **Alliage**, **Argile**, **Dérive**, **Bronze**, **Jade**, **Tirette**, **Silex** et **Kick** couvrent tables d’ondes, analogique, FM, distorsion de phase, textures atmosphériques, objets résonants, orgue, claviers modélisés et percussions synthétisées.

Le sampler gère zones, couches de vélocité, round robin, contrôleurs/articulations SFZ et lecture depuis le disque. Batterie, Drum Machine, Instrument Layer, Instrument Selector et Nuée proposent kits, instruments par touche, couches, sélection et sons granulaires. Les instruments d’usine à échantillons se téléchargent séparément ; les modèles de son peuvent être absents de la version publiée.

[![Synthétiseur Colosse à tables d’ondes avec filtres et enveloppes](docs/images/cydaw-colosse.png)](docs/images/cydaw-colosse.png)

Construisez les chaînes de piste avec EQ, compression, limitation, saturation, délais, réverbérations, simulations d’amplis/baffles/micros, effets créatifs audio et effets MIDI. Pression, Fournaise, Écho Bande, Velours, Patine, Halo, Tranche, Finition et Sonomètre fournissent des outils dédiés au mixage. LFO, enveloppes, séquences, aléatoire, macros et suiveurs modulent les paramètres. Les conteneurs organisent les chaînes en série, parallèle, mid/side, multibandes ou sélectionnables.

### Du graphe à votre propre outil

Reliez les ports typés audio, MIDI et contrôle, exposez les paramètres et préparez les presets. Modifiez le graphe pendant qu’il joue : les changements arrivent en fondu, sans clic, et les échos, les enveloppes et les notes tenues continuent. Concevez séparément le grand éditeur et la carte de module compacte. Exportez un `.cydawdevice` éditable pour une autre installation compatible, ou compilez en **VST3, CLAP et LV2** avec les compilateurs/SDK requis. Les cibles d’export Windows et Linux x64 sont documentées ; une compilation croisée ne valide pas à elle seule le fonctionnement du plugin dans un hôte Linux. L’export macOS est reporté.

[![Graphe CyDaw reliant instrument à tables d’ondes, enveloppe, gain et filtre de voix](website/assets/workshop-showcase.png)](website/assets/workshop-showcase.png)

## Fonctionnalités

- **Édition audio et MIDI** : zoom de timeline, découpe/redimensionnement des clips, prises/comping, étirement temporel, piano roll, expressions par note et automation.
- **Mixage et routage** : bus, envois, sidechains, compensation de latence, pistes mono à 7.1 et entrées/sorties virtuelles.
- **Instruments et effets externes** — Jouez des instruments **VST3 et CLAP** au clavier ou depuis des clips MIDI. Routez leurs sorties supplémentaires vers des tranches séparées du mixeur. Les effets audio **VST3, CLAP, LV2 et JSFX** sont hébergés en mode isolé, avec un éditeur JSFX intégré.
- **Synchronisation du transport** : MIDI Clock, MTC/MMC, JACK Transport et Ableton Link avec des pairs compatibles. Chaque protocole partage des données temporelles différentes ; la synchronisation ne transporte pas l’audio.
- **Contrôleurs** : apprentissage MIDI/OSC, manette ou clavier informatique, plages de valeurs, courbes et retour bidirectionnel.
- **Échange de projets** : lecteurs pour Ableton Live, Bitwig, Studio One, REAPER, FL Studio, Ardour, LMMS, Zrythm, DAWproject et AAF ; la fidélité varie. Consultez le rapport d’import et comparez à un rendu de référence.
- **Bibliothèque sonore** : dossiers locaux et banques téléchargeables, catégories, favoris et filtres de tempo/tonalité ; la recherche facultative par description utilise un modèle téléchargé séparément.
- **Assistant IA et automatisation** — **Aide → Assistant IA**, `cydawctl` et MCP local partagent 64 fonctions réparties en 15 catégories pour Studio, les graphes, Cinéma, Mix DJ, Fonderie et l’Atelier Plugin. Activez MCP local, puis copiez son adresse et son jeton pour vous connecter ; le profil **Free** ne demande que l’adresse. [Guide de l’assistant et de MCP](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/mcp).
- **Anglais et français** : interface et documentation illustrée, avec navigation HTML, recherche, images et schémas.

## Banques de sons et documentation

Les échantillons ne sont pas stockés dans ce dépôt. Ouvrez **Options > Banques de sons** pour télécharger les banques libres à l’emplacement choisi. Le dépôt fournit les cartes/catalogues ; les [crédits et licences d’usine](content/factory/LICENCE.txt) identifient leurs sources. Copiez les médias externes séparément pour transférer un projet ou un périphérique éditable.

Ouvrez **Aide > Manuel utilisateur** ou appuyez sur **Ctrl+F1** pour lire le manuel de votre version. CyDoc ouvre `Documentation/Documentation.html` et lit le dossier `DocData/` en local, même hors ligne. La copie en ligne est actualisée lors du déploiement GitHub Pages. [Documentation française](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/welcome) · [English documentation](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/welcome).

Commencez par [votre premier son](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/welcome/first-project), les [réglages audio](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/setup) ou le [dépannage](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/troubleshooting). Le manuel CyDoc 0.2.0 généré localement propose des parcours guidés, des étapes avec résultats attendus, des schémas accessibles et un graphe de signal avec vue textuelle. **Ctrl+Maj+F1** ouvre l’aide contextuelle ; **F1** seul sélectionne l’Arrangement du Studio.

---

## Installation

**Vous utilisez déjà CyInstaller ?** Enregistrez votre projet et choisissez **Aide → Rechercher des mises à jour**. Pour une copie portable gérée par CyInstaller, vous pouvez aussi lancer **CyInstallerUpdate** dans son dossier. [Téléchargez le manuel hors ligne](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-documentation.zip) pour le consulter séparément.

L’**Alpha 0.79.5** prend en charge Windows 10/11 x64 et Ubuntu 24.04 x64. [Tous les téléchargements et SHA-256](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.5).

| Système | Installateur hors ligne | Portable autonome |
| --- | --- | --- |
| Windows x64 | [Setup .exe](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-win-x64-setup.exe) | [ZIP portable](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-win-x64-portable.zip) |
| Ubuntu 24.04 x64 | [.run](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-linux-x64-setup.run) · [.deb](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-linux-x64.deb) | [ZIP portable](https://github.com/MrMybal/CyDaw/releases/download/v0.79.5/CyDaw-0.79.5-linux-x64-portable.zip) |

Exécuter le setup ou extraire tout le ZIP portable dans un dossier accessible en écriture. Pour un .deb local : `sudo apt install ./CyDaw-0.79.5-linux-x64.deb` ; aucun dépôt APT éditeur n’est ajouté. Lancer CyDaw, choisir la carte/paire de sortie, puis télécharger les banques souhaitées dans Options. Les données portables restent sous UserData ; déplacer tout le dossier.

Le setup Windows et le .run Linux proposent désormais **CyDaw** comme nom du dossier final et permettent de choisir une autre destination accessible en écriture, avec les permissions nécessaires à la portée choisie. Les installations existantes gardent leur emplacement réel, y compris un ancien dossier `CyDaw-CyInstaller`. Pour le changer, suivre la [réinstallation avec conservation des données](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/setup/updates). Le .deb natif reste géré par APT sous `/opt/mrmybal.cydaw`.

**Aide > Rechercher des mises à jour** utilise le moteur CyInstaller de cette installation ou copie portable. Les mises à jour utilisent GitHub en HTTPS et les SHA-256, sans signature cryptographique de l’éditeur. Les anciens essais signés locaux demandent une migration par nouvelle installation ; [lire le guide](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/setup/updates). Sauvegarder les projets et médias sources.

## Sources, compilation et bibliothèques nécessaires

> **Moteur audio natif :** l'intégration audio utilise désormais **CyAudioCore**,
> qui gère **CyDSP** en interne pour le calcul DSP, y compris les plugins internes/exportés.
> Le desktop Windows et le worker isolé compilent sans JUCE. CyAudioCore assure
> l’audio/MIDI, les fichiers et l’hébergement VST3/CLAP/LV2/JSFX ; CyUI assure l’interface. Voir le
> [guide de compilation](docs/CyAudioCoreIntegration.md) et le
> [bilan de validation et limites restantes](docs/NativeRelease.fr.md).

[Guide de paquetage local](.cyinstaller/README.md).

<details>
<summary><strong>Compilation Windows depuis les sources</strong></summary>

Prérequis : **Visual Studio 2022** avec outils C++/SDK Windows, **CMake 3.24+**, **Git/Git LFS**, **Python 3.12+** et **Node.js 22+/npm** pour la documentation. CMake récupère la révision fixée de CyUI ; CyAudioCore gère sa dépendance CyDSP. l’accès au dépôt CyUI est requis s’il est restreint. Préparer le SDK partagé FFmpeg séparément. NASM active la génération native de code EEL2 ; sans lui, ysfx utilise son interpréteur portable.

```powershell
git lfs install
git clone https://github.com/MrMybal/CyDaw.git
cd CyDaw
python tools/setup_ffmpeg.py
cmake --preset desktop-windows-wasapi -DCYDAW_BUILD_V2=ON
cmake --build build/windows-wasapi --config Release --target CyDAW2
& '.\build\windows-wasapi\CyDAW2_artefacts\Release\CyDAW 2.exe'
```

La compilation prépare aussi le worker et la documentation hors ligne. Pour compiler toutes les cibles configurées et exécuter les vérifications :

```powershell
cmake --build --preset desktop-windows-wasapi --parallel 2
ctest --preset desktop-windows-wasapi --parallel 2
```

Voir [l’utilisation de la version de test](docs/V2_TEST_BUILD.md), la [configuration CyUI](src/v2/CyUI.cmake), la [préparation FFmpeg](third_party/FFMPEG.md) et la [génération documentaire](.CyDocBuild/README.md). Les autres pilotes audio et chaînes d’export de plugins ont leurs propres prérequis. Le preset WASAPI désactive les pilotes audio ASIO/JACK ; JACK Transport est une intégration distincte. Voir les [formats et exports de plugins](docs/PLUGIN_FORMATS.md).

</details>

---

## Licence

CyDaw est distribué sous la [GNU Affero General Public License v3](LICENSE) (AGPL-3.0). Le projet est maintenu par Cyberalien. Les bibliothèques, banques de sons et scripts tiers gardent leurs propres conditions.

### Bibliothèques tierces

| Bibliothèque · sources | Licence · texte | Utilisation / périmètre |
| --- | --- | --- |
| [CyAudioCore](https://github.com/MrMybal/CyAudioCore) / [CyDSP](https://github.com/MrMybal/CyDSP) | MIT pour les sources originales ; les composants tiers gardent leurs conditions | Audio/MIDI, codecs, sources, hôtes de plugins et calcul DSP interne. L’intégration du SDK ASIO reste dans l’application. |
| [Dear ImGui](https://github.com/ocornut/imgui) | [MIT](third_party/imgui/LICENSE.txt) | Interface native ; les composants stb incorporés conservent leurs notices. |
| [CyUI](https://github.com/MrMybal/CyUI) | [MIT](https://github.com/MrMybal/CyUI/blob/6ef01cfcdb197f3a89d64618ce5ef8818c704728/LICENSE) | Contrôles d’interface et vues audio partagés. L’accès aux sources dépend des permissions du dépôt. |
| [Composants d’édition CyUI](https://github.com/MrMybal/CyUI) | [MIT et conditions permissives des composants](https://github.com/MrMybal/CyUI/blob/6ef01cfcdb197f3a89d64618ce5ef8818c704728/THIRD_PARTY_NOTICES.md) | ImGuiColorTextEdit, Lexilla, en-têtes Scintilla et données de langages SciTE. Notices dans `Licenses/CyUI`. |
| [CyMCPSDK](https://github.com/MrMybal/CyMCPSDK) | [MIT](https://github.com/MrMybal/CyMCPSDK/blob/e562c731a146d599e3404718ea8414bb5b96b66d/LICENSE) | Chat intégré, serveur MCP natif et CLI. Notices dans `Licenses/CyMCPSDK`. |
| [Client CyModelHub](https://github.com/MrMybal/CyModelHub) | [MIT](https://github.com/MrMybal/CyModelHub/blob/bda477b76f563fef6b02213fe630a87530399c9f/LICENSE-MIT) | Catalogue CLAP partagé, résolution stricte et installation déléguée ; seul le client C++20 est lié. Service installé séparément. Notices dans `Licenses/CyModelHub`. |
| [CLAP](https://github.com/free-audio/clap) | [MIT](third_party/clap/LICENSE) | API d’hébergement dans le worker et export natif CLAP. |
| [LV2](https://lv2plug.in/) | [ISC](third_party/lv2/COPYING) | API/métadonnées d’export natif ; CyAudioCore fournit le moteur d’hébergement LV2 et ses notices. |
| [ysfx](https://github.com/jpcima/ysfx) | [Apache-2.0](third_party/ysfx/LICENSE) | Compilation/exécution JSFX dans le worker isolé. |
| [WDL](https://www.cockos.com/wdl/) | [Conditions de type zlib](third_party/ysfx/thirdparty/WDL/LICENSE.txt) | EEL2 et LICE utilisés par ysfx. |
| [stb](https://github.com/nothings/stb) / [dr_libs](https://github.com/mackron/dr_libs) | [Domaine public ou MIT](third_party/ysfx/thirdparty/stb/LICENSE) ; [domaine public ou MIT-0](third_party/ysfx/thirdparty/dr_libs/LICENSE) | Fonctions image/audio de JSFX. |
| [Ableton Link 3.1.2](https://github.com/ableton/link) | [GPL-2.0-or-later](third_party/ableton-link/LICENSE.md) | Synchronisation du tempo et de la phase du transport. |
| [Standalone Asio](https://github.com/chriskohlhoff/asio) | [Boost Software License 1.0](third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt) | Réseau de Link ; distinct du SDK de pilote audio ASIO de Steinberg. |
| [JACK2](https://github.com/jackaudio/jack2) | [LGPL-2.1-or-later](third_party/jack-transport/COPYING) | En-têtes de transport ; bibliothèque/serveur externe chargé dynamiquement à l’utilisation. |
| [FFmpeg shared libraries](https://ffmpeg.org/) | [LGPL-3.0-or-later et notices des composants](third_party/FFMPEG.md) | Décodage vidéo, vignettes et bande son du mode Cinéma ; SDK partagé Windows, non lié aux exports natifs de plugins. |
| [Zstandard](https://github.com/facebook/zstd) | [BSD-3-Clause](third_party/zstd/LICENSE) | Décodage des données compressées des projets Zrythm. |
| [Pugl](https://github.com/lv2/pugl) | [ISC](third_party/pugl/COPYING) | Éditeurs natifs Linux X11/OpenGL ; dépendance d’export, pas une application Linux publiée. |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc) | [MIT](https://github.com/MrMybal/CyDoc/blob/9837f815cdaa67e3206f68e15d04f4700f040dbf/LICENSE) | Lecteur HTML hors ligne ; Node.js, marked, Prism et esbuild servent à générer la documentation. |

Ce tableau indexe les principaux composants ; il ne remplace pas leurs notices transitives. Conserver `LICENSE` et le dossier `Licenses/` de l’archive, notamment `Licenses/CyUI`, `Licenses/FFmpeg` et `Licenses/PluginFormats`. Les polices et codecs conservent aussi leurs notices. Les dépendances facultatives et outils de compilation ne changent pas la licence de CyDaw. Voir les [dépendances des formats](third_party/PLUGIN_FORMAT_DEPENDENCIES.md), celles du [transport](third_party/TRANSPORT_DEPENDENCIES.md) et les [conditions de FFmpeg](third_party/FFMPEG.md).

## Références et liens

- [Présentation](https://mrmybal.github.io/CyDaw/?lang=fr) · [Manuel français](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/welcome) · [English manual](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/welcome).
- [Notes de version](VERSION.fr.md) · [Alpha 0.79.5](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.5) · [Toutes les versions](https://github.com/MrMybal/CyDaw/releases).
- [Dépôt des sources](https://github.com/MrMybal/CyDaw) · [Suivi des problèmes](https://github.com/MrMybal/CyDaw/issues).

<details>
<summary><strong>Références techniques, majoritairement en français</strong></summary>

- [Interface et port de contrôle](docs/V2_INTERFACE.md) · [Architecture](docs/ARCHITECTURE.md).
- [Sampler](docs/SAMPLER.md) · [Synthés](docs/SYNTHES.md) · [Prisme](docs/PRISME.md) · [Batterie](docs/BATTERIE.md) · [Kick](docs/KICK_ET_ELECTRO.md).
- [Effets de studio](docs/EFFETS_STUDIO.md) · [Effets de mixage](docs/EFFETS_MIXAGE.md) · [Effets créatifs/MIDI](docs/EFFETS_CREATIFS.md) · [Amplis et micros](docs/AMPLIS_ET_MICROS.md).
- [Bibliothèque](docs/BANQUE_DE_SONS.md) · [Modèles de son](docs/SOUND_MATCHING.md) · [Édition audio](docs/EDITION_AUDIO.md).
- [Cinéma](docs/CINEMA.md) · [Traitements](docs/TRAITEMENTS.md) · [Synchronisation du transport](docs/TRANSPORT_SYNC.md).
- [Contrôleurs](docs/CONTROLEURS.md) · [Modulateurs](docs/MODULATEURS.md) · [Conteneurs](docs/CONTENEURS.md) · [MCP](tools/mcp/README.md).

</details>
