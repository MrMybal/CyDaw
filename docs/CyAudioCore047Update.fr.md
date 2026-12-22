# CyAudioCore 0.2.1 / CyDSP 0.4.7 : mise à jour du 22 décembre 2026

## Versions intégrées

- CyAudioCore : `42dfba10a04b1d597c1d3cfd3c6190e79e576f10` (0.2.1, lecture FLAC et CVE-2020-0499 corrigées).
- CyDSP : `0ff7a8693103724153b02c79985dc7b4b2fbd51b` (0.4.7 et corrections non publiées).
- Versions précédentes : CyAudioCore `8716ce6`, CyDSP `c1d9a52` (0.4.0), voir la [mise à jour 0.4](CyAudioCore040Update.fr.md).

Les révisions sont fixées dans `.github/actions/audio-dependencies/action.yml`. GitHub ne
peut les récupérer qu'une fois ces commits poussés dans les deux dépôts : pousser CyDSP,
puis CyAudioCore, puis CyDaw.

## Adaptations dans CyDaw

- `cmake/CyAudioCoreLinux.cmake` : le correctif Linux de `MidiConnection.cpp` n'est plus appliqué
  quand CyAudioCore déclare lui-même les constructeurs (depuis `a78e5df`) ; il cassait la compilation.
- `tests/AsioDriverTests.cpp` : une sortie en double est refusée avant l'ouverture du pilote, avec
  `invalid_argument` au lieu de `channel_mismatch`.

## Défaut trouvé pendant la comparaison

L'export de l'arrangement n'attendait pas les échantillons encore en cours de chargement. Juste après
l'ouverture d'un projet, des notes de sampler pouvaient entrer en retard dans le fichier, et deux
exports du même projet différaient. `renderOfflineWaves` attend maintenant ces échantillons, et une note
attend le sien (10 s au plus). Le défaut ne dépend pas des bibliothèques.

## Vérifications

| Contrôle | Résultat |
| --- | --- |
| Suite CyDaw, Windows x64 Release | 160 / 160, dont 6 tests qui sautent une partie faute de banque, de modèle ou d'outil installé |
| 24 projets modèles, 12 premières secondes, anciennes et nouvelles bibliothèques | 23 identiques au bit près ; `12-tous-les-instruments` non comparé (son ouverture dépasse les 30 s du port de commande, avec l'ancienne version aussi) |
| Cinq exports successifs de cinq projets à échantillons | Identiques dès le premier |
| CyAudioCore et CyDSP sous Linux (GCC 13.3) | Compilés comme CyDaw les utilise ; tests non lancés |

Non vérifié : CyDaw complet sous Linux avec ces révisions, vraie carte son, plug-ins exportés dans d'autres
logiciels, écoute humaine.
