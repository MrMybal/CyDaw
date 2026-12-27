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
sourceRevision: 8e7a555b0807dae0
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

## Automation d'un clip {#clip-automation}
**Automation** au-dessus du piano roll ouvre des couloirs sous les vélocités : volume, panoramique ou n'importe quel réglage des périphériques de la piste, un couloir chacun. Leurs courbes appartiennent au clip : elles suivent ses temps et sa boucle, partent avec lui quand on le déplace ou le copie, et valent aussi dans le Lanceur. Hors du clip, le réglage reprend sa valeur ou l'automation de la piste. Voir [les courbes](doc:automation#clip-lanes).

## Contrôleurs d'un clip {#clip-controllers}
Ouvrez **Automation** au-dessus du piano roll. Cliquez sur le nom d’un couloir et ouvrez **Contrôleurs MIDI, envoyés à l'instrument**. Sélectionnez un contrôleur (CC 0 à 119), le pitch bend ou la pression de canal. La réaction dépend de l’instrument. Dans les instruments de CyDAW, l’expression (CC 11) règle le volume sauf si le son utilise déjà ce contrôleur.

**Essayez la pédale de sustain.** Choisissez le CC 64. Par double-clic, posez un point haut juste avant la fin d’une note et un point bas un temps plus tard. Lancez le clip avec un son de piano. La note doit résonner jusqu’au second point. Les couloirs de pédale maintiennent chaque valeur jusqu’au point suivant. Pour dessiner une courbe continue, choisissez la modulation (CC 1) et utilisez le crayon à côté d’**Automation**. Maintenez Maj pour tracer des paliers sur la grille.

L’enregistrement capture les gestes avec les notes. Quand vous rejouez par-dessus la prise, seul le passage où vous manipulez un contrôleur remplace la courbe correspondante. Annuler rétablit ensemble les notes et les courbes. Si vous démarrez la lecture au milieu du clip, les contrôleurs reprennent les valeurs de cet instant. L’import et l’export de fichiers MIDI conservent ces courbes.

## Transformer et réutiliser {#transform}
Dans l'arrangement, un clip dont **Boucle** est active et qui est plus long que sa boucle la rejoue jusqu'à sa fin, comme il la dessine : tirer le bas de son bord droit pour ajouter des tours. Les notes hors de ses bords restent là, grisées dans le piano roll, sans être jouées. Voir [les bords et la boucle d'un clip](doc:studio#window).

Dupliquer les clips pour des variations puis éditer leurs notes. Les traitements humanisent, égrènent, changent les durées ou ajoutent des échos en une application annulable. Arpège, Accords, Gamme et Écho de notes transforment plutôt le MIDI entrant avant l'instrument ; ce n'est pas la réécriture hors ligne des notes enregistrées.

Continuer avec les [synthés](doc:synths), les [traitements de notes](doc:processing#midi) et [l'automation](doc:automation).
