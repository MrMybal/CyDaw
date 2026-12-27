# Passerelle MCP stdio de CyDaw

[Documentation française](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/mcp) · [English documentation](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/en/mcp)

Pour un client MCP Streamable HTTP, ouvrir **Aide → Assistant IA** dans CyDaw. Cliquer sur **Activer MCP local**, puis sur **Copier l’adresse**. Le profil **Protégé**, utilisé en l’absence de choix enregistré, demande en plus le jeton affiché par **Copier le jeton** et ne modifie la session que si l’assistant y est autorisé. **Free**, **Local contrôlé** et **Jeton seul** restent disponibles ; un choix déjà enregistré est conservé. Le chat, cydawctl et le serveur local partagent le même registre. Le manuel fourni avec l’application détaille les quatre profils.

Les instructions ci-dessous concernent les clients qui lancent la passerelle Python via stdio.

Le serveur HTTP natif utilise **CyMCPSDK 0.8.0** et publie
`http://127.0.0.1:<port>/.well-known/cymcp` sur son port existant. Cette annonce
publique contient uniquement `protocol`, `name`, `version`, `path` et
`requiresToken`, y compris avec les profils Jeton seul et Protégé. Elle ne
contient ni jeton ni catalogue d’outils. `version` correspond à la version du
serveur MCP renvoyée lors de l’initialisation. CyMCPHub gère le scan des ports ;
CyDaw ne lance aucun scan MCP.

La compilation utilise en priorité `../CyMCPSDK` (surcharge possible avec
`CYDAW_CYMCPSDK_SOURCE_DIR`), sinon le dépôt GitHub à la révision
`721df76c33e49d7d7b05bb55dc388e2b2207184b`. Le SDK est compilé depuis les sources ;
son transport HTTP nécessite libcurl (`CURL_ROOT` peut désigner son installation).
`cydawctl --version` indique la version et la révision réellement utilisées.
Le test `cydaw2_assistant` vérifie aussi l’annonce et `probe_local_mcp` ;
`tests/v2_assistant_check.py` accepte `--hub <CyMCPHubMcp.exe>` pour vérifier
la détection par scan dans une configuration isolée.

Le serveur natif propose 64 fonctions dans 15 catégories. Les cinq outils de la passerelle standard couvrent la découverte,
les schémas à la demande, les appels, la lecture et le filtrage des ressources. `view:"categories"` expose les comptes
et `category` limite la recherche. Les fonctions métier utilisent des préfixes
(`tracks.list_tracks`, `session.set_tempo`, `workshop.control`, etc.).
`cydawctl call/describe` accepte encore les noms historiques.
Le grep natif conserve le résultat pour ses pages suivantes. Code Mode embarqué,
index documentaire configurable et traces CyInsight sont optionnels ; voir
[configuration et exemples](../../docs/CYMCPSDK_080.md).

Un agent (Claude Code, Claude Desktop, tout client MCP) pilote CyDAW par
ce serveur : ouvrir un projet ou un modèle, poser des pistes et des notes,
placer des périphériques, tourner leurs paramètres, lancer le transport,
capturer la fenêtre, exporter le mix.

## Comment ça marche

- CyDAW écoute un **port de contrôle local** (`127.0.0.1:47820`) : une
  requête JSON par ligne, une réponse par ligne. `CyDAW 2.exe --control-port=N`
  change le port, `--control-port=0` le désactive.
- `cydaw_mcp_server.py` parle MCP (JSON-RPC sur stdin/stdout) avec l'agent
  et traduit chaque outil en requête sur ce port. Pas de dépendance :
  Python 3 seul. Si le DAW ne répond pas, le serveur le lance
  (`CYDAW_EXE`, par défaut le build `agent-graph`).

## Claude Code

Le fichier `.mcp.json` à la racine du projet déclare le serveur : ouvrir le
dossier dans Claude Code suffit (il demande d'approuver le serveur du
projet la première fois). Sinon, à la main :

```bash
claude mcp add cydaw -- python <dossier de CyDAW>/tools/mcp/cydaw_mcp_server.py
```

## Claude Desktop

Dans `claude_desktop_config.json` :

```json
{
  "mcpServers": {
    "cydaw": {
      "command": "python",
      "args": ["<dossier de CyDAW>/tools/mcp/cydaw_mcp_server.py"],
      "env": { "CYDAW_EXE": "<dossier de CyDAW>/build/agent-graph/CyDAW2_artefacts/Release/CyDAW 2.exe" }
    }
  }
}
```

## Composer et suivre un rendu

Consultez le [guide livré aux agents](../../docs/AssistantGuide.md) et vérifiez
les fonctions présentes dans la version active. En MCP natif, cherchez
`{"query":"render"}` avec `cy_tools_search`, puis lisez le schéma avec
`cy_tools_describe`. Le serveur Python utilise les noms sans préfixe.

| Étape | MCP natif | Port de contrôle ou passerelle Python |
|---|---|---|
| Vérifier le projet et les pistes | `session.session_status`, `tracks.list_tracks` | `status` |
| Ajouter une partition par piste | `clips.add_midi_clips` | `add_midi_clips` |
| Contrôler ou compléter un clip | `clips.list_notes`, `clips.add_notes` | `list_notes`, `add_notes` |
| Enregistrer une copie | `session.save_project_copy` | `save_project_copy` |
| Préécouter ou exporter | `render.render_arrangement` | `render_arrangement` |
| Reprendre le suivi ou annuler | `render.render_status`, `render.cancel_render` | `render_status`, `cancel_render` |

Utilisez le champ `trackId` tel quel si le schéma le demande. Pour un champ
`track`, envoyez `"track-id:123"` en remplaçant 123 par l’identifiant obtenu
avec `tracks.list_tracks`. Sur le port historique, un nom de piste unique convient
aussi. L’identifiant MIDI de `status` et la clé de routage de `list_tracks`
ont des rôles différents.

`add_midi_clips` valide jusqu’à 512 clips et 16 384 notes sur une piste par
appel. Une erreur de validation laisse le lot entier en attente de correction.
Les lots précédents restent appliqués. Les indices d’erreur commencent à zéro.
Les clips sont placés en noires depuis le début du morceau, les notes en noires
depuis le début du clip. Une courbe par note va de 0 à 1 sur sa durée.
Vérifiez `clipIds` et `notesAdded`, puis relisez avec `list_notes`. Utilisez
`clipId` pour distinguer deux clips de même nom. Les automations utilisent
des secondes. Enregistrez une nouvelle copie `.cydaw` avec `save_project_copy`
et conservez les médias et banques associés.

### Exemple MCP natif

Envoyez cet objet à `cy_tools_call` avec un nouveau chemin dans le dossier
autorisé. Conservez le `jobId` renvoyé.

```json
{"name":"render.render_arrangement","arguments":{"path":"D:/Audio/master-01.wav","from":0,"to":228,"analyze":true}}
```

Interrogez la même instance toutes les une à deux secondes. Si la connexion a
été coupée avant réception de l’identifiant, utilisez le chemin exact à la
place de `jobId`. Vérifiez les plages du dernier rendu associé à ce chemin.

```json
{"name":"render.render_status","arguments":{"path":"D:/Audio/master-01.wav"}}
```

### Exemple sur le port historique

Envoyez une ligne à la fois ; le client y ajoute le jeton de la session
(voir **Sécurité** plus bas).
L’option `async:true` rend la main dès l’acceptation. Sans cette option,
l’ancien appel attend la fin, y compris au-delà de 30 secondes. Le client
doit prévoir son propre délai de lecture. Les deux passerelles MCP activent
automatiquement le suivi asynchrone.

```jsonl
{"cmd":"render_arrangement","path":"D:/Audio/master-02.wav","from":0,"to":228,"async":true}
{"cmd":"render_status","jobId":"IDENTIFIANT_REÇU"}
```

Une instance conserve les 32 derniers rendus asynchrones jusqu’à sa fermeture.
Un seul rendu hors ligne peut être actif. Pendant `queued`, `running`,
`cancelling` ou `publishing`, continuez le suivi. L’annulation prend un
`jobId` et reste possible avant `publishing`. Attendez `cancelled`, `failed`
avec son erreur ou `completed` avec le format, la durée et les fichiers vérifiés.
Une déconnexion ne justifie pas un second export.

### Choisir le format

Sans précision, le rendu est un WAV stéréo à 48 kHz et 24 bits. L’extension de
`path` choisit entre WAV, FLAC, AIFF et OGG. `sampleRate` accepte 44100, 48000,
88200, 96000, 176400 et 192000 ; `bitsPerSample` accepte 16, 24 et, en WAV
seulement, 32 (virgule flottante). Avec `stems:true`, `path` est un dossier
existant et `format` (`wav`, `flac`, `aiff` ou `ogg`) donne le format des
pistes. Un extrait tiré d’un master par `sourceJobId` garde sa fréquence.

```jsonl
{"cmd":"render_arrangement","path":"D:/Audio/master.flac","sampleRate":96000,"async":true}
{"cmd":"render_arrangement","path":"D:/Audio/pistes","stems":true,"format":"wav","bitsPerSample":32,"async":true}
```

### Commandes de la passerelle Python seulement

| Commande | Usage |
|---|---|
| `external_synth` | Choisir le port et le canal MIDI, régler le retour audio et la latence du synthétiseur matériel |
| `missing_files` | Sons, plug-ins et serveurs que le projet ne trouve pas : `list`, `retry`, `locate`, `search`, `stop`, `allow_server`, `start` |
| `arrangement_edit` | Copier, couper, coller, dupliquer, scinder, supprimer, rogner, répéter, étirer, décaler le contenu ou consolider plusieurs clips audio et MIDI |
| `question` | Lire la question affichée par CyDaw (travail non enregistré) et y répondre |
| `audio_settings`, `set_audio_device` | Surcharges, carte son débranchée, rendu parallèle (`parallelRendering`), décalage d’enregistrement (`recordingOffsetMs`, de -500 à 500) |

`missing_files` avec `allow_server` et `question` avec `answer: "discard"`
demandent l’accord de la personne : le premier contacte un serveur du réseau,
auquel Windows présente ses identifiants, le second abandonne du travail.
Dans `foundry` et `cinema`, `close` refuse de fermer une session non
enregistrée, sauf avec `discard: true`.

### Comparer deux passages

Pour entendre une modification, utilisez `from` et `to` en secondes ou
`ranges` avec 1 à 64 plages ordonnées sans chevauchement. Le moteur traite
en une passe le morceau depuis zéro jusqu’à la fin du dernier passage, effets
compris. Pour réécouter exactement une prise existante, précisez en plus
`sourceJobId` avec l’identifiant d’un master stéréo continu commençant à zéro.
Les nouvelles modifications du projet seront alors ignorées.

```json
{"name":"render.render_arrangement","arguments":{"path":"D:/Audio/comparaison.wav","sourceJobId":"IDENTIFIANT_DU_MASTER","ranges":[{"from":0,"to":12},{"from":90,"to":102}]}}
```

Avec `analyze:true`, un master stéréo ou un montage de 600 secondes maximum
renvoie le niveau intégré en LUFS, une estimation de crête vraie en dBTP
par suréchantillonnage ×4 et la corrélation gauche/droite si les deux canaux
ont de l’énergie. Les mesures portent sur le WAV produit dans son ensemble.

### Réutiliser une phrase dans un sampler

Une fois le WAV terminé, passez son chemin absolu dans le tableau `files`
de `devices.new_sampler`. Conservez ce média avec le projet. Un nom comme
`C4.wav` indique la note de base. Avec l’identifiant de la nouvelle piste,
vérifiez `ready`, `failed` et `missingFiles` via `devices.sampler_status`.
Lisez ensuite `devices.list_parameters` pour obtenir les clés complètes.
Réglez celle qui finit par `.sampler.grains` à 1 avec `devices.set_parameter`.
Une automation sur `.sampler.grainPosition` déplace la lecture dans la source
entre 0 et 1. Ajoutez les notes, enregistrez une copie et vérifiez le média
et la courbe après réouverture.

## Outils

La passerelle Python propose 173 commandes. Le tableau présente les usages courants.

| Outil | Rôle |
|---|---|
| `launch` | Lance CyDAW s'il est fermé |
| `status` | Projet, tempo, transport, boucle, vue, pistes, clips, périphériques |
| `open_project`, `save_project` | Fichiers `.cydaw` |
| `list_templates`, `load_template` | Les modèles du mode actif (Studio, Fonderie, Cinéma, DJ) ; chargement en copie éditable pour Fonderie/Cinéma |
| `import_project` | Un projet Ableton (`.als`), Bitwig (`.bwproject`), Studio One (`.song`) ou DAWproject (`.dawproject`) ouvert dans un nouveau projet CyDAW, avec un rapport de ce qui n'est pas passé |
| `transport` | `play`, `stop`, `toggle`, `rewind`, position en secondes |
| `set_tempo`, `set_loop`, `set_master_gain` | Tempo, boucle, master |
| `add_midi_track`, `add_audio_track` | Nouvelles pistes |
| `set_track` | Gain, pan, mute, solo, nom |
| `add_notes`, `list_notes`, `clear_notes` | Notes en temps (noire = 1) |
| `clip_lanes` | Lisez les courbes d’un clip MIDI ou écrivez des points en temps (noire = 1). Utilisez `cc.0` à `cc.119` ou `pressure` (0 à 127), et `pitchbend` (−1 à 1). Par exemple, `"lanes": {"cc.64": [[0,127],[2,0]]}` maintient la pédale pendant deux temps. |
| `list_devices`, `insert_device` | Préréglages d'usine, modules, nœuds |
| `list_parameters`, `set_parameter` | Les knobs publiés d'une piste, par clé |
| `set_view` | 1 arrangement, 2 clip, 4 lanceur, 7 graphe, 8 bus, 9 mixeur |
| `snapshot` | PNG de la fenêtre |
| `export_mix` | Export WAV du master (attend la fin par défaut) |
| `new_project`, `quit` | Projet vide ; fermer le DAW |
| `remove_track` | Supprime une piste MIDI (les pistes audio ne se suppriment pas dans l'application) |
| `graph_edit` | Inspecter et recâbler un graphe pendant la lecture, ou gérer ses fonctions réutilisables |
| `get_track_graph`, `remove_device` | Lire le graphe d'une piste, retirer un nœud |
| `update_notes`, `remove_notes`, `set_midi_clip`, `remove_clip` | Éditer les notes et les clips |
| `list_audio_clips`, `add_audio_clip`, `move_audio_clip`, `duplicate_audio_clip` | Clips audio dans l'arrangement |
| `list_automation`, `add_automation`, `clear_automation` | Automation de gain |
| `modulate`, `remove_modulation` | Un LFO (ou autre source) câblé sur un paramètre, avec vitesse et étendue |
| `launch_scene`, `launch_clip`, `stop_track`, `stop_launcher` | Le lanceur |
| `arm`, `record` | Armer, enregistrer (MIDI ou audio) |
| `undo`, `redo` | Par portée : midi, graph, arrangement |
| `move_track` | Réordonner (audio entre audio, MIDI entre MIDI) ; `set_track` règle aussi `colour` et `inputBus` |
| `add_midi_clip`, `set_midi_clip` | Clips MIDI : position (`startBeats`, 16 temps par scène du lanceur), longueur, bouclage, nom, couleur |
| `describe_node_type`, `describe_node`, `add_node`, `connect`, `disconnect`, `set_node`, `set_node_parameter`, `expose_parameter`, `add_comment`, `remove_comment` | Le graphe libre : poser une carte, tirer ou couper un câble, renommer, régler n'importe quel paramètre, publier, commenter |
| `list_plugins`, `add_plugin`, `remove_plugin`, `move_plugin`, `list_plugin_parameters`, `set_plugin_parameter`, `show_plugin_editor` | Plugins VST3 sur les pistes audio ; `add_automation` accepte `plugin` + `parameter` |
| `set_audio_clip`, `stretch_audio_clip`, `split_audio_clip`, `crossfade_audio_clip`, `set_audio_clip_bounds`, `range_edit` | Édition audio fine : fondus, gain, tempo source, mode de stretch, découpe, crossfade, bornes et boucle, plage (split, crop, silence) |
| `list_buses`, `add_bus`, `set_bus`, `remove_bus` | Bus virtuels ; le graphe d'un bus s'édite avec `track = "master"` ou `"bus:<nom>"` |
| `audio_settings`, `set_audio_device` | Périphérique audio : type, sorties, entrées, fréquence, taille de bloc |
| `import_midi`, `export_midi`, `set_launch_quantization` | Fichiers MIDI ; quantification du lanceur |
| `samples_status`, `sample_folders`, `sample_cache`, `scan_samples`, `search_samples`, `select_sample`, `preview_sample`, `set_sample`, `classify_samples` | L'explorateur de samples : dossiers, cache, scan (tempo et tonalité détectés à l'analyse), recherche par catégorie / type / tag / durée, écoute, édition, classification CLAP |

Ressources MCP : `cydaw://status`, `cydaw://devices`, `cydaw://templates`,
`cydaw://buses`, `cydaw://plugins`, `cydaw://audio`, `cydaw://samples`,
`cydaw://track/{piste}/graph`, `cydaw://track/{piste}/notes`. Prompt :
`compose` (démarche guidée).

Hors de portée, faute de fonction dans le moteur : tempo variable dans le
temps, annulation globale (l'undo est par portée), création de modules
réutilisables et édition de leur interface, inversion d'un clip audio.

Sécurité : le port n'écoute que sur 127.0.0.1 et chaque requête porte un
jeton (`"token"`). CyDAW en tire un au hasard à chaque session et le dépose dans
`%APPDATA%/CyDAW/control-<port>.token` (Linux : `~/.config/CyDAW/`, copie
portable : `UserData/config/CyDAW/`), un fichier que seul l'utilisateur peut
lire et qui disparaît avec la session. Ce serveur le lit tout seul : rien à
régler. `CYDAW_CONTROL_TOKEN` dans l'environnement impose un jeton choisi ;
définie mais vide, elle ouvre le port sans jeton (tests). Une session
automatisée (`--silent` avec `--control-port=N`) n'en demande pas non plus.

Une requête tient sur une ligne de 64 Mio au plus. Plusieurs clients sont
servis à la fois ; un client muet est quitté au bout de cinq minutes.

Les pistes se désignent par leur nom ou par leur index dans la liste
pistes audio puis pistes MIDI (celle de `status`).

## Test rapide sans agent

```bash
python tools/mcp/cydaw_mcp_check.py
```

Lance le DAW si besoin, ouvre le modèle « basse et nappes », ajoute une
piste, des notes, tourne un paramètre, édite, module, automatise, pose un
clip audio, et écrit une capture dans `artifacts/mcp/`. Il ne démarre pas la
lecture. Le même script tourne dans ctest (`cydaw_mcp_check`, port 47821,
ferme le DAW qu'il a lancé) — DAW fermé pendant ctest, comme pour les
autres tests.
