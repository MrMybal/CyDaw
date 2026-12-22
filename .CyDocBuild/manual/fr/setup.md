---
id: setup
title: Audio, MIDI et premier lancement
description: Choisir les sorties audio, le tampon et les entrées MIDI.
section: Manuel / Bien démarrer
parent: welcome
order: 1
kind: guide
previous: welcome
next: workspace
sourceRevision: ce1161f08b6a882c
---

## Vue d’ensemble {#overview}

Exécuter le setup adapté, ou extraire toute l’archive portable avant de lancer CyDaw. Garder DLL, polices, documentation et worker à côté. Commencer par Windows Audio/WASAPI. ASIO est disponible dans les paquets Windows compilés avec ce backend et son SDK ; la liste des pilotes dépend de la compilation. Un vumètre actif ne prouve pas que les canaux matériels choisis vont aux enceintes.


~~~image
{"id": "figure-signal-flow", "src": "assets/signal-flow-fr.svg", "alt": "Contrôler tout le trajet de sortie.", "title": "Contrôler tout le trajet de sortie.", "controls": "minimal"}
~~~

*Contrôler tout le trajet de sortie.*


## Installation et mises à jour CyInstaller {#updates}

Choisissez la distribution selon votre usage :

| Distribution | Installation et mises à jour | Données utilisateur |
| --- | --- | --- |
| Setup Windows ou .run Linux | Exécuter le setup hors ligne. **Aide > Rechercher des mises à jour** appelle le moteur `_cyinstall` de cette installation. | Les emplacements AppData Windows ou XDG Linux existants et les documents personnels restent en place. |
| .deb Ubuntu | Installer le paquet local téléchargé avec APT. CyInstaller recherche/télécharge le prochain .deb et confie son installation à APT. Aucun dépôt APT éditeur n’est ajouté. | Emplacements XDG normaux par utilisateur, hors de `/opt/mrmybal.cydaw`. |
| ZIP portable géré | Extraire l’archive complète dans un dossier accessible en écriture. Lancer CyDaw ou **CyInstallerUpdate** fourni. Cette copie se met à jour directement avec son propre moteur `_cyinstall`. | `UserData/config`, `data`, `cache`, `logs` et `Documents` dans cette copie ; garder tout le dossier lors d’un déplacement. |

**Choisir l’emplacement.** Le setup Windows propose `%LOCALAPPDATA%/Programs/CyDaw` pour l’utilisateur courant, ou `Program Files/CyDaw` pour la machine. Le .run Linux propose `~/.local/opt/CyDaw`, ou `/opt/CyDaw` pour la machine. Un autre dossier vide peut être choisi, avec les permissions nécessaires à cette portée ; Program Files n’est pas obligatoire. Le .deb natif utilise à la place l’emplacement fixe `/opt/mrmybal.cydaw` géré par APT.

**Une installation existante reste sur place.** Corriger le nom proposé ne déplace pas une copie gérée déjà installée dans `CyDaw-CyInstaller` ; les mises à jour continuent dans son emplacement enregistré. Pour changer d’emplacement : fermer CyDaw, sauvegarder réglages, projets et médias sources, puis désinstaller avec le CyInstaller de cette copie en conservant configuration et données. Réinstaller avec le setup de confiance dans une destination vide, en gardant la même portée utilisateur/machine, puis contrôler réglages et projets avant de retirer une sauvegarde. Ne pas renommer le dossier d’une installation gérée, modifier ses reçus/entrées de registre ou ajouter un suffixe pour contourner un dossier occupé. Le déplacement du dossier complet d’un portable géré reste pris en charge.

Les mises à jour utilisent le dépôt public configuré **MrMybal/CyDaw** en HTTPS et vérifient les SHA-256. Ce mode GitHub **ne fournit pas de signature cryptographique de l’éditeur**. Un contrôle en échec ou un fichier altéré est refusé ; ce n’est pas un résultat « à jour ». Les résultats en cache/hors ligne sont identifiés.

Ouvrir **Aide > Rechercher des mises à jour**, puis **Ouvrir CyInstaller**, laisse la session ouverte. **Plus tard** permet de continuer. Accepter une mise à jour demande la fermeture normale : enregistrer le travail ou annuler la fermeture. CyInstaller applique la mise à jour et relance CyDaw avec `--cy-updated-from`. Le démarrage est confirmé après initialisation de l’interface et des données ; plusieurs démarrages non confirmés proposent le retour arrière disponible. Mises à jour et retours arrière portables préservent les dossiers UserData déclarés de cette copie sans modifier une autre copie. Garder aussi les médias sources des projets.

**Anciennes copies :** les archives Alpha publiques utilisaient les réglages globaux et n’avaient pas d’updater portable géré. Sauvegarder ces réglages/projets ; le nouveau portable démarre avec ses propres réglages locaux et ne déplace pas l’ancien profil silencieusement. Les installations d’essai Ed25519 locales 0.79.1 refusent une transition ordinaire vers des métadonnées GitHub non signées. Fermer l’application, sauvegarder les données, désinstaller l’ancienne copie gérée en conservant configuration/données, puis utiliser le nouveau setup de confiance dans un dossier vide. Les chemins de données existants restent inchangés. Ne supprimer ni réécrire les reçus `_cyinstall` pour contourner cette politique.

## Carte, fréquence et tampon {#device}
Dans Options > Réglages audio choisir pilote, carte, fréquence et tampon. Activer la paire reliée aux enceintes. Sur une carte multicanal, les sorties 1/2 peuvent différer de la paire choisie dans son mixeur matériel. Lire un signal connu à faible niveau et contrôler dans l'ordre piste, master, sortie sélectionnée et monitoring matériel.

Un petit tampon réduit le retard mais demande une exécution plus régulière. L'augmenter si le son craque ou si les surcharges montent. Garder une fréquence compatible avec la session et les applications utilisant un pilote partagé. Installer ASIO n'ajoute pas ce backend au paquet WASAPI.

**Craquements** compte les blocs calculés trop tard depuis le démarrage : s'il monte pendant la lecture, agrandir le tampon. **Rendre les pistes sur plusieurs cœurs** répartit les pistes indépendantes sur le processeur ; le son est le même, la case ne sert qu'à comparer ou à laisser des cœurs libres.

Les prises sont placées sous ce qui a été entendu : la latence annoncée par la carte et celle des effets sont retirées d'office. Si une carte annonce mal la sienne, régler **Décalage d'enregistrement** : une valeur positive avance les prises. Pour le trouver, relier une sortie à une entrée, enregistrer un clic et comparer les deux.

Si la carte est débranchée, la lecture s'arrête, la prise en cours est gardée et CyDAW reprend la carte dès qu'elle revient.

## MIDI et écoute {#midi}
Dans Options > Contrôleurs et entrées > Matériel détecté, activer l'entrée MIDI voulue, sélectionner une piste instrument et jouer. Une piste audio demande une source ou entrée d'enregistrement ; un clip MIDI demande un instrument. Armer la piste et contrôler entrée et écoute avant d'enregistrer. Ctrl+K active le clavier musical de l'ordinateur ; octave, vélocité et aperçu des touches se trouvent dans l’onglet Clavier musical de cette même fenêtre.

## Emplacements et déplacements {#storage}
Options > Emplacements liste caches, périphériques, presets, banques, exports et sessions des modes. Utiliser ce panneau pour changer les dossiers gérés. Les grandes banques peuvent être sur un disque de données ; caches et échantillons sources ont des rôles différents. Conserver projet et sons référencés pour déplacer le travail.

Si tout semble correct mais que rien ne sort, suivre le [dépannage](doc:troubleshooting#silence). Continuer avec [l'espace de travail](doc:workspace) et [l'enregistrement](doc:studio#recording).

## Fréquence d’affichage {#display-frame-rate}

Dans **Options > Fréquence d'affichage**, choisir **30, 60 ou 120 FPS**. La valeur par défaut est **60 FPS**. Le choix prend effet immédiatement et reste enregistré pour le prochain lancement. Il limite le rafraîchissement animé dans tous les modes, y compris les panneaux détachés ; il ne change ni la fréquence audio ni le tampon. L’interface descend à 12 FPS au repos. Les projets complexes peuvent s’afficher sous le maximum choisi.
