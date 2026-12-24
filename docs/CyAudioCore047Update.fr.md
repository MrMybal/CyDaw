# CyAudioCore 0.2.1 / CyDSP 0.4.7 : mises à jour des 22 et 24 décembre 2026

## 24 décembre 2026

### Versions intégrées

- CyAudioCore : `99b3fcfa84ddf6e4f6b57382cf8bdff9292fb4a1` (0.2.1 et corrections de l'audit : fichiers, plug-ins isolés, boucles, MIDI).
- CyDSP : `478a1715ad2cb8857eb67b3444c92640e577c6b8`. Seule la documentation change depuis `0ff7a86`.

Le protocole des plug-ins isolés passe en version 5 : `CyDAW 2.exe` et `CyDAWPluginWorker.exe` doivent venir
de la même compilation. GitHub ne peut récupérer ces commits qu'une fois poussés : pousser CyAudioCore avant CyDaw.

### Ce que CyDaw y gagne

- Un plug-in qui ouvre un menu ou un sélecteur de fichiers n'est plus arrêté, et la surveillance des plug-ins n'attend plus leur interface.
- Des fichiers FLAC et OGG particuliers ne font plus planter la lecture ou l'export.
- Les fichiers MIDI qui contiennent des blocs de type inconnu sont importés.

La lecture en boucle de `ReadAheadSource`, le synthétiseur et la MPE de CyAudioCore changent aussi ; CyDaw ne les utilise pas.

### Défaut trouvé dans CyDaw

CyDaw annonçait les formats M4A, AAC et WMA et les refusait tous, avant cette mise à jour aussi : il ouvre
les fichiers comme des flux, et les décodeurs de Windows demandent un chemin. `AudioFormatManager::createReaderFor`
leur donne maintenant le chemin, et les fenêtres de choix de fichiers proposent ces formats. Ils restent refusés sous Linux.

### Vérifications

| Contrôle | Résultat |
| --- | --- |
| Suite CyAudioCore, Windows x64 Release | 27 / 27, dont les cinq suites de plug-ins |
| Suite CyDaw, Windows x64 Release | 163 / 163, dont 6 tests qui sautent une partie faute de banque, de modèle ou d'outil installé. `cydaw2_transport_sync_check` a échoué quand d'autres sessions CyDaw tournaient en même temps, puis réussi 8 fois sur 8 seul |
| 24 projets modèles, 12 premières secondes, anciennes et nouvelles bibliothèques, banques chargées | 24 identiques au bit près |
| WAV, AIFF, FLAC, OGG, MP3, M4A, AAC et WMA lus par les deux versions de CyAudioCore, avec 120 sauts dans chaque fichier | Mêmes échantillons |
| Pistes découpées en WAV, FLAC, OGG et MP3, anciennes et nouvelles bibliothèques | Identiques au bit près |
| Mêmes pistes en M4A, AAC et WMA | Calées sur la version WAV, au même niveau |
| CyAudioCore et CyDSP sous Linux (GCC 13.3) | Compilés comme CyDaw les utilise ; tests non lancés |

Non vérifié : CyDaw complet sous Linux avec ces révisions, vraie carte son, plug-ins du commerce, écoute humaine.

## 22 décembre 2026

### Versions intégrées

- CyAudioCore : `42dfba10a04b1d597c1d3cfd3c6190e79e576f10` (0.2.1, lecture FLAC et CVE-2020-0499 corrigées).
- CyDSP : `0ff7a8693103724153b02c79985dc7b4b2fbd51b` (0.4.7 et corrections non publiées).
- Versions précédentes : CyAudioCore `8716ce6`, CyDSP `c1d9a52` (0.4.0), voir la [mise à jour 0.4](CyAudioCore040Update.fr.md).

Les révisions sont fixées dans `.github/actions/audio-dependencies/action.yml`. GitHub ne
peut les récupérer qu'une fois ces commits poussés dans les deux dépôts : pousser CyDSP,
puis CyAudioCore, puis CyDaw.

### Adaptations dans CyDaw

- `cmake/CyAudioCoreLinux.cmake` : le correctif Linux de `MidiConnection.cpp` n'est plus appliqué
  quand CyAudioCore déclare lui-même les constructeurs (depuis `a78e5df`) ; il cassait la compilation.
- `tests/AsioDriverTests.cpp` : une sortie en double est refusée avant l'ouverture du pilote, avec
  `invalid_argument` au lieu de `channel_mismatch`.

### Défaut trouvé pendant la comparaison

L'export de l'arrangement n'attendait pas les échantillons encore en cours de chargement. Juste après
l'ouverture d'un projet, des notes de sampler pouvaient entrer en retard dans le fichier, et deux
exports du même projet différaient. `renderOfflineWaves` attend maintenant ces échantillons, et une note
attend le sien (10 s au plus). Le défaut ne dépend pas des bibliothèques.

### Vérifications

| Contrôle | Résultat |
| --- | --- |
| Suite CyDaw, Windows x64 Release | 160 / 160, dont 6 tests qui sautent une partie faute de banque, de modèle ou d'outil installé |
| 24 projets modèles, 12 premières secondes, anciennes et nouvelles bibliothèques | 23 identiques au bit près ; `12-tous-les-instruments` non comparé (son ouverture dépasse les 30 s du port de commande, avec l'ancienne version aussi) |
| Cinq exports successifs de cinq projets à échantillons | Identiques dès le premier |
| CyAudioCore et CyDSP sous Linux (GCC 13.3) | Compilés comme CyDaw les utilise ; tests non lancés |

Non vérifié : CyDaw complet sous Linux avec ces révisions, vraie carte son, plug-ins exportés dans d'autres
logiciels, écoute humaine.
