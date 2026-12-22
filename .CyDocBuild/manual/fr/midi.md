---
id: midi
title: Notes et expressions MIDI
description: Éditer les notes, leur vélocité et leurs expressions.
section: Manuel / Composer et éditer
parent: studio
order: 5
kind: guide
previous: studio
next: audio
sourceRevision: d5d387c1cf3b661a
---

## Vue d’ensemble {#overview}

Un clip MIDI contient des notes ; l'instrument les transforme en son. Ouvrir l'Éditeur affiche le piano roll : temps horizontal, hauteur verticale. Vélocité, contrôleurs et expressions dépendent de l'instrument : écouter avec le son réellement choisi.


~~~image
{"id": "figure-midi", "src": "assets/midi-fr.png", "alt": "Une phrase ouverte dans l'éditeur de notes.", "title": "Une phrase ouverte dans l'éditeur de notes.", "controls": "minimal"}
~~~

*Une phrase ouverte dans l'éditeur de notes.*


## Dessiner et éditer les notes {#notes}
Double-cliquer ajoute/retire ; le clic droit efface. Sélectionner avant de déplacer à la souris ou aux flèches. Tirer un bord règle la durée ; choisir la grille rythmique. Alt peut suspendre le magnétisme. Q quantifie : comparer avant/après plutôt que supposer que toute note doit tomber exactement sur un temps. La vélocité dessine les accents individuels ; le volume de piste change toute la phrase.

## Jeu et expressions {#expression}
Régler la polyphonie. Poly permet les chevauchements ; Mono et Legato changent notes tenues et glissé. Dessiner hauteur/gain par note pour les courbes individuelles. Maintien et relâchement déterminent la suite après note-off. Ctrl+K active le clavier musical de l'ordinateur ; son octave peut sortir des zones du sampler. Un clavier MIDI est entendu de la même façon quel que soit son canal ; un contrôleur MPE, qui en utilise un par note, garde ses inflexions note par note.

## Transformer et réutiliser {#transform}
Dans l'arrangement, un clip dont **Boucle** est active et qui est plus long que sa boucle la rejoue jusqu'à sa fin, comme il la dessine : tirer son bord droit pour ajouter des tours. Coupé au milieu d'un tour, il garde les mêmes notes, écrites en clair.

Dupliquer les clips pour des variations puis éditer leurs notes. Les traitements humanisent, égrènent, changent les durées ou ajoutent des échos en une application annulable. Arpège, Accords, Gamme et Écho de notes transforment plutôt le MIDI entrant avant l'instrument ; ce n'est pas la réécriture hors ligne des notes enregistrées.

Continuer avec les [synthés](doc:synths), les [traitements de notes](doc:processing#midi) et [l'automation](doc:automation).
