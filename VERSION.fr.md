# CyDaw — Notes de version

[Retour au README](README.fr.md) · [English](VERSION.md)

## 0.79.5 · Alpha · Windows et Linux

- Enregistrez et dessinez les contrôleurs MIDI (CC 0 à 119), le pitch bend et la pression de canal dans un clip. En réenregistrement, seule la portion que vous rejouez change. Les courbes suivent le clip dans ses boucles, ses copies et le Lanceur.
- Échangez ces courbes par fichier MIDI et importez-les depuis REAPER et Ardour. Les instruments VST3 et LV2 reçoivent les contrôleurs qu’ils prennent en charge.
- Ouvrez et enregistrez plus vite les gros projets. Annulez en une seule fois le déplacement d’un clip dans le Lanceur, notes et automation comprises.
- Retrouvez vos entrées MIDI même si le système renumérote les ports. CyDaw mémorise une entrée absente et l’ouvre dès son retour.
- Conservez les favoris et les notes des banques hors ligne. Si le système ne peut pas mettre un fichier à la corbeille, CyDaw le laisse en place.

[Version et téléchargements](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.5).

## 0.79.4 · Alpha · Windows et Linux

- Ouvrez les clips dans des fenêtres séparées, automatisez les clips MIDI et ramenez le son d’un synthétiseur matériel sur sa piste instrument.
- Modifiez un graphe pendant la lecture et transformez un groupe de nœuds en fonction réutilisable.
- Retrouvez sons, préréglages, instruments et modèles dans une seule bibliothèque, avec 76 nouveaux préréglages de bruitages.
- Ouvrez les fichiers M4A, AAC et WMA. Les exports hors ligne attendent le chargement des échantillons. Cette version améliore aussi la précision temporelle et la récupération des projets.
- L’assistant, la ligne de commande et le serveur MCP natif partagent désormais 64 fonctions dans 15 catégories. Les 14 ajouts couvrent les clips et notes MIDI, l’automation, les graphes, les paramètres, les échantillonneurs, le gain du master, les copies de projet et les rendus hors ligne. Conservez l’identifiant du rendu pour en reprendre le suivi après une reconnexion ou l’annuler.
- La passerelle MCP Python propose désormais 173 commandes, dont le pilotage des synthétiseurs matériels et l’édition de plusieurs clips à la fois.

[Version et téléchargements](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.4).

## 0.79.3 · Alpha · Windows et Linux

- CyMCPSDK 0.8.0, avec 50 fonctions applicatives découvrables à la demande dans 13 catégories.
- Code Mode embarqué est activé par défaut dans les binaires fournis. Enchaîner plusieurs API applicatives et retourner uniquement le résultat utile ; `CYDAW_MCP_CODE_MODE=0` permet d'utiliser la passerelle standard.
- L'index documentaire est activé par défaut. Découvrir le guide IA livré et le manuel CyDoc complet sans charger leur contenu au démarrage. `CYDAW_MCP_DOCUMENTATION=0` le désactive ; un index personnalisé reste configurable.
- Grep natif des résultats avec contexte et pagination sur le résultat conservé, en préservant profils d'accès, schémas, annulation et propriété.
- Exemples CLI, aide hors ligne anglais/français et paquets locaux Windows/Linux actualisés.

[Release et téléchargements](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.3).

## 0.79.2 · Alpha · Windows et Linux

Version native Windows x64 et Ubuntu 24.04 x64. L’application reste expérimentale.

- CyInstaller 0.1.0 (révision officielle 410d520) avec mode GitHub explicite : HTTPS et SHA-256, sans signature éditeur ni clé de signature.
- Setup Windows, .run/.deb Linux et portables complets autonomes, chacun avec son moteur `_cyinstall`. Réglages, données et documents portables restent sous UserData et survivent aux déplacements, mises à jour et retours arrière.
- Intégration CyUI 1.3.0 courante, catalogue de modèles CyModelHub et bureau Linux natif. Aucun paquet applicatif macOS n’est fourni.
- Manuel hors ligne bilingue CyDoc 0.2.0, parcours clarifiés, étapes guidées et schémas/graphe accessibles.
- Les anciens essais Ed25519 locaux exigent une migration explicite par nouvelle installation ; une mise à jour ordinaire ne peut pas réduire leur politique de confiance. Voir [installation et mises à jour](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/setup/updates).

[Release et tous les téléchargements](https://github.com/MrMybal/CyDaw/releases/tag/v0.79.2). Le comportement audio/GPU matériel et les plugins tiers dépendent du système ; consulter les limites connues du manuel.

## 0.79.1 · CyInstaller · préparation locale

- Installation et mises à jour déléguées à CyInstaller 0.1.0, avec métadonnées Ed25519 signées, confirmation du démarrage et retour arrière.
- **Aide > Rechercher des mises à jour** utilise le moteur installé. Les copies portables proposent le relais par setup ; les réglages et projets existants restent en place.
- CyMCPSDK 0.7.5 avec annonce MCP publique et corrections de découverte `35d2d4f`.
- Les paquets CyInstaller sont produits localement par `tools/release_cyinstaller.py` ; ces paquets de validation signés n’ont pas été publiés publiquement.

**0.79.0 · Alpha 4 · Windows x64**<br>
**Tag `v2-0.79.0-alpha.4`**

Le nom public reste CyDaw. Les cibles de compilation, l’exécutable `CyDAW 2.exe` et les tags conservent leur nomenclature interne.

## Alpha 4 · Profils d’accès MCP local

- CyMCPSDK 0.7.2 ajoute quatre profils d’accès. **Free** s’applique en l’absence de choix enregistré. Une fois le serveur activé, l’adresse locale suffit pour lire et modifier une session.
- **Local contrôlé** applique les autorisations de session, **Jeton seul** exige un jeton et **Protégé** combine les deux. Les profils déjà choisis sont conservés.
- Ouvrir **Aide → Assistant IA → Activer MCP local**, puis **Copier l’adresse**. Les arguments restent validés. Le guide bilingue hors ligne détaille les profils et les options de ligne de commande.

[Sources de l’Alpha 4](https://github.com/MrMybal/CyDaw/tree/v2-0.79.0-alpha.4) · téléchargements retirés

## Alpha 3 · Assistant IA et automatisation

- Ouvrir **Aide → Assistant IA** pour connecter une API ou un service de modèles local compatible. Le chat, `cydawctl` et le serveur MCP local partagent 50 outils.
- Piloter les graphes, Cinéma, Mix DJ, Fonderie et l’Atelier Plugin en plus de Studio. Les modifications requièrent **Autoriser les modifications de session**. Les commandes d’import et d’export utilisent le dossier médias et exports choisi.
- L’archive portable inclut le CLI, les notices CyMCPSDK et le guide hors ligne mis à jour en anglais et en français. [Guide de l’assistant et de MCP](https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/mcp).

[Sources de l’Alpha 3](https://github.com/MrMybal/CyDaw/tree/v2-0.79.0-alpha.3) · téléchargements retirés

## Alpha 2 · Instruments et livraison de session

Jouer les instruments VST3 et CLAP en MIDI et router leurs sorties supplémentaires vers le mixeur. Cette mise à jour a aussi introduit la carte de tempo et le rendu de session. [Alpha 2](https://github.com/MrMybal/CyDaw/tree/v2-0.79.0-alpha.2).

## Alpha 1 · Moteur audio natif

Cette Alpha remplace l’intégration JUCE par **CyAudioCore**, qui utilise sa dépendance **CyDSP** pour les traitements natifs. Le desktop, le worker isolé, les périphériques audio/MIDI, les codecs et les exports VST3/CLAP/LV2 natifs compilent sans JUCE. Les anciens adaptateurs, éditeurs et outils JUCE ont été retirés ; les rapports historiques de comparaison restent consultables.

- WASAPI et ASIO via l’intégration PortAudio/SDK GPL portée par l’application.
- Hébergement isolé VST3, CLAP, LV2 et JSFX, avec mise en veille des plugins.
- Pont contrôleur/MIDI direct pour le clavier de l’ordinateur et contrôleurs programmables.
- Contrôles de modules nommés, filtres de bibliothèque plus clairs, automation Master/bus dans Arrangement et dézoom MIDI étendu.
- Cadence d’interface configurable et commandes de fenêtre Windows intégrées.
- Retours CUE ASIO corrigés, longueur exacte des enregistrements WAV et silence après pause DJ lors des transitions Studio/Cinéma.
- Aide CyDoc illustrée anglais/français, intégralement consultable hors ligne.

[Alpha 1](https://github.com/MrMybal/CyDaw/tree/v2-0.79.0-alpha.1).

Extraire l’archive complète et conserver DLL, documentation, polices et notices avec l’exécutable. Les banques d’usine se téléchargent séparément. Les projets personnels de test et les modèles de son inachevés sont exclus.

## Validation et limites restantes

Voir le [bilan de livraison native](docs/NativeRelease.fr.md), les [comparaisons](docs/CyAudioCoreComparison.fr.md), la [mise à jour CUE/export](docs/CyAudioCore040Update.fr.md) et la [correction audio entre modes](docs/CinemaDcFix.fr.md).

La migration ne garantit pas un rendu identique au bit près pour tous les anciens projets. Le projet historique 08 présente encore environ **0,49 dB** d’écart au niveau de sa chaîne, ainsi qu’une différence sur le premier bloc après rechargement. Ces constats restent documentés. La livraison historique 0.79.0 ne contenait pas d’application Linux/macOS ; la 0.79.2 ajoute Ubuntu 24.04 ; l’export de plugins macOS reste reporté. Compiler des plugins natifs exige les sources et les outils C++ adaptés. La compatibilité des plugins et imports doit aussi être vérifiée avec les projets habituels de l’utilisateur.

L’ancien main JUCE est conservé par `archive/juce-main-2026-11-17`. Les anciens téléchargements ont été retirés. Leurs [tags Git et leur historique source](https://github.com/MrMybal/CyDaw/tags) restent disponibles.
