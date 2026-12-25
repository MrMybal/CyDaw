---
id: studio
title: Studio : arranger et enregistrer
description: Composer un morceau avec des pistes audio et MIDI.
section: Manuel / Composer et éditer
order: 3
kind: guide
previous: workspace
next: midi
sourceRevision: 21904a6bacbc419f
---

## Vue d’ensemble {#overview}

Arrangement construit un morceau sur une timeline musicale commune. Les pistes audio jouent des enregistrements, les pistes MIDI des instruments et les bus reçoivent d'autres pistes. Chaîne, fader, sorties et automation appartiennent à la piste, pas au clip courant. Le Lanceur utilise les mêmes pistes.


~~~image
{"id": "figure-studio", "src": "assets/studio-fr.png", "alt": "Une phrase de notes originale et un clip audio dans l'Arrangement.", "title": "Une phrase de notes originale et un clip audio dans l'Arrangement.", "controls": "minimal"}
~~~

*Une phrase de notes originale et un clip audio dans l'Arrangement.*


## Ajouter pistes et clips {#clips}
Utiliser le plus/menu Piste ou glisser les fichiers du Navigateur/explorateur. Un son déposé sur une piste audio devient un clip à cet instant. Utilisé sur une piste MIDI, il devient plutôt une source de sampler. Double-cliquer une piste MIDI vide crée un clip ; double-cliquer un clip ouvre l'Éditeur.

Glisser un clip le déplace dans le temps ou sur une piste compatible. Ses bords le rognent sans rien perdre. Scinder au curseur avec S (clips audio et MIDI), copier, couper et coller avec Ctrl+C, X et V, dupliquer avec Ctrl+D et retirer avec Suppr. Ctrl+Z reprend les gestes du Studio dans l'ordre où ils ont été faits, y compris une piste supprimée. Ajouter des fondus aux raccords audio. Reverse inverse le temps ; la polarité change le signe de l'onde, une autre opération.

## Bords, boucle et contenu d'un clip {#window}
Un clip, audio ou MIDI, est une fenêtre sur son contenu. Rentrer un bord cache la musique qui dépasse ; le ressortir la retrouve. Le bord gauche garde la musique à sa place dans le morceau.

| Geste | Effet |
| --- | --- |
| Glisser un bord | Rogner ou rallonger. Au-delà du contenu : du silence, ou la boucle si elle est active. |
| Bas du bord droit | Répéter le clip : sa boucle s'active et tourne jusqu'au bord. |
| Fin du premier tour, moitié basse | Longueur de la boucle. |
| Alt + glisser un bord | Étirer le clip jusque-là. |
| Ctrl + glisser le clip | Décaler le contenu sous les bords, qui ne bougent pas. |
| Coins du haut | Fondus d'entrée et de sortie d'un clip audio. |
| Ctrl+Maj+J | Consolider : un clip sans boucle qui sonne pareil. |

La boucle se place n'importe où dans le clip : ce qui la précède est joué une fois, puis elle tourne jusqu'à la fin. L'Inspecteur donne les mêmes réglages en nombres : début, durée, décalage, début et longueur de boucle. L'Éditeur montre en grisé ce que les bords cachent. Un clip audio à plusieurs prises doit être aplati avant d'être répété. Les projets faits avant cette version gardent leur son.

## Enregistrer {#recording}

**Objectif :** obtenir un clip enregistré et réécoutable. **Pré-requis :** [entrée configurée](doc:setup#midi), piste compatible et instrument chargé pour les notes.

~~~steps
{
  "items": [
    {
      "title": "Préparer",
      "body": "Choisir entrée et piste destination ; armer cette piste.",
      "result": "La piste prévue est armée et reçoit le signal.",
      "troubleshooting": "Vérifier entrée, instrument et monitoring. Éviter la double écoute matériel/logiciel."
    },
    {
      "title": "Enregistrer",
      "body": "Placer le curseur, définir une boucle si besoin, puis lancer l’enregistrement et jouer.",
      "result": "La prise est capturée sur la piste armée.",
      "troubleshooting": "Si rien n’arrive, contrôler l’entrée avant de réessayer sur une copie du projet."
    },
    {
      "title": "Réécouter",
      "body": "Arrêter et inspecter le clip, puis le relire. Plusieurs passages audio peuvent devenir des prises à sélectionner dans Prises.",
      "result": "Le clip reproduit la performance. Garder les enregistrements originaux avec le projet.",
      "troubleshooting": "Suivre [aucun son](doc:troubleshooting#silence) si le clip existe mais reste muet."
    }
  ]
}
~~~

## Terminer l'arrangement {#song}
Fixer tempo et signature avant le calage musical. Donner noms et couleurs utiles. Ajouter l'automation pour les changements temporels et router les pistes liées dans un bus. Garder des versions éditables avant les changements de structure. Contrôler master et queues d'effets avant le rendu.

Continuer avec [MIDI](doc:midi), [audio](doc:audio), [Lanceur](doc:launcher) et [export](doc:import-export).
