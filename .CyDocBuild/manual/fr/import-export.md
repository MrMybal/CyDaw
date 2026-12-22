---
id: import-export
title: Enregistrer, importer et rendre
description: Enregistrer les projets, importer des contenus et rendre l’audio.
order: 32
kind: guide
previous: mixing
next:
section: Manuel / Composer et éditer
parent: studio
sourceRevision: b3c3b8a59e65f9d9
---

## Vue d’ensemble {#overview}

Enregistrer garde la structure éditable. Exporter rend l'audio ou fabrique un appareil/plugin distribué. Importer traduit et peut perdre les états non gérés. Garder projets et médias d'origine jusqu'à validation du résultat.


~~~image
{"id": "figure-startup", "src": "assets/startup-fr.svg", "alt": "Enregistrer l'éditable avant rendu ou génération d'un autre format.", "title": "Enregistrer l'éditable avant rendu ou génération d'un autre format.", "controls": "minimal"}
~~~

*Enregistrer l'éditable avant rendu ou génération d'un autre format.*


## Session et médias {#save}
Nommer les projets Studio et garder sources/edits. Fonderie/Cinéma ont documents et traitements séparés ; l'enregistrement DJ est une performance rendue. .cydawdevice garde un graphe, pas le morceau complet. Vérifier les médias manquants à la réouverture avant de supprimer une source. Copier le seul exécutable ou JSON du projet n'est pas une sauvegarde des médias.

## Importer d'autres projets {#import}
Fichier > Importer ouvre une nouvelle session et rapporte les pertes. Lecteurs : Live .als, Bitwig .bwproject, Reaper .rpp, FL Studio .flp, Ardour, LMMS, Zrythm, DAWproject et AAF ; MIDI avec audio voisin sert de repli. Studio One .song est approximatif : préférer l'interchange compatible. Les instruments natifs peuvent devenir des équivalents CyDAW sans timbre garanti ; les plugins externes des cartes manquantes. Automation, envois, dossiers et effets varient : lire le rapport et comparer au rendu de référence.

## Rendre et vérifier {#render}

**Objectif :** produire un fichier audio et contrôler sa livraison. **Pré-requis :** projet enregistré, médias disponibles et mix écouté.

~~~steps
{
  "items": [
    {
      "title": "Définir le rendu",
      "body": "Choisir mix/pistes séparées, plage, destination, fréquence et format/profondeur disponibles. Prévoir une traîne pour délai/réverbe.",
      "result": "La plage inclut début, fin et queues d’effets souhaitées."
    },
    {
      "title": "Rendre",
      "body": "Lancer le rendu vers la destination choisie. Un limiteur master ne répare pas une source écrêtée.",
      "result": "Un fichier audio est écrit ; le projet éditable reste disponible."
    },
    {
      "title": "Contrôler le fichier",
      "body": "Réimporter ou lire le résultat dans un autre lecteur. Vérifier début, fin, silences, ordre des canaux et sonie.",
      "result": "Le fichier livre la plage et les canaux attendus sans coupure involontaire."
    }
  ]
}
~~~

Un rendu s'écrit en WAV (16, 24 ou 32 bits virgule flottante), FLAC ou AIFF (16 ou 24 bits), ou Ogg Vorbis (compressé avec perte), de 44,1 à 192 kHz. En 16 bits, un très léger bruit (dither) évite les paliers sur les sons faibles. Pour un disque ou une diffusion en 44,1 kHz, choisir cette fréquence ici plutôt que convertir le fichier ensuite.

Le plugin demande son bundle et ses ressources ; un graphe transféré exige un schéma compatible et ses médias externes. Compiler pour une cible ne valide pas son exécution. Voir [formats](doc:plugin-formats), [Fonderie](doc:foundry#saving), [Cinéma](doc:cinema#delivery) et [licences](doc:licenses).
