---
id: shortcuts
title: Référence clavier et souris
description: Retrouver les raccourcis clavier et les gestes de souris.
section: Manuel / Référence
order: 34
kind: guide
previous: workspace
next:
sourceRevision: c3c46906ed29fe75
---

## Vue d’ensemble {#overview}

Les commandes suivent l'éditeur au focus et le mode actif. Texte/code gardent la frappe. CyDoc s'ouvre dans le navigateur et gère ses propres touches. Des assignations matérielles peuvent ajouter des fonctions : les vérifier si une touche diffère.


~~~image
{"id": "figure-timeline", "src": "assets/timeline-fr.svg", "alt": "La bande à deux axes garde le temps attrapé sous le pointeur.", "title": "La bande à deux axes garde le temps attrapé sous le pointeur.", "controls": "minimal"}
~~~

*La bande à deux axes garde le temps attrapé sous le pointeur.*


## Global et espaces de travail {#global}
| Touche | Action |
| --- | --- |
| Ctrl+F1 | Ouvrir le manuel. |
| Ctrl+Maj+F1 | Aide du mode/éditeur actif. |
| Ctrl+N / Ctrl+O / Ctrl+S | Nouveau/ouvrir/enregistrer selon la session active. |
| Ctrl+Maj+S | Enregistrer sous. |
| Ctrl+Z / Ctrl+Y / Ctrl+Maj+Z | Annuler / rétablir ; dans le Studio, dans l'ordre où les choses ont été faites. |
| Ctrl+J | Masquer/restaurer le panneau inférieur. |
| Ctrl+Maj+J | Consolider les clips choisis de l'arrangement. |
| F1 / F2 | Arrangement / Lanceur Studio. |
| F3 / F4 / F5 / F6 | Périphériques / Graphe / Mixeur / Éditeur. |
| F7 / F8 / F9 | Atelier / Routage / Bibliothèque. |
| F10 / F11 | Mix DJ / Fonderie. |
| Ctrl+K | Clavier musical de l'ordinateur. |
| Ctrl+M | Apprentissage des contrôleurs. |
| ? | Ouvrir la référence CyDoc des raccourcis. |

Cinéma réutilise les touches de fonction pour ses outils inférieurs ; suivre ses libellés. Dans CyDoc, Ctrl+K ouvre la recherche ; Échap la ferme ou réduit une image agrandie ; Précédent/Suivant du navigateur retrouve les pages visitées.

## Transport et édition {#editing}
| Geste | Contexte et résultat |
| --- | --- |
| Espace | Lecture/pause du mode ; simulateur dans l'Atelier. |
| Origine / R / L | Retour/enregistrement/boucle du Studio quand il possède les touches. |
| S / Ctrl+D / Suppr | Scinder au curseur / dupliquer / supprimer si proposé. |
| Ctrl+X / C / V | Couper / copier / coller dans l'éditeur actif. |
| Ctrl+Maj+V / Ctrl+T | Fonderie : coller en mixant / rogner. |
| M / Maj+M | Fonderie : marqueur / région de sélection. |
| Q / Maj+flèches | Quantifier / changer d'octave au piano roll. |
| Double-clic / clic droit note | Ajouter/retirer / effacer. |

## Souris et graphe {#mouse}
La bande temporelle glissée de côté déplace, bas/haut zoome ; double-clic cadre. Ctrl+molette zoome Arrangement/Cinéma autour du pointeur ; Maj+molette parcourt le temps. Fonderie : molette zoome l'onde et Ctrl+molette sa hauteur. Piano roll : Alt+molette règle les rangées.

Graphe : Tab/double-clic cherche, F cadre (encore F : tout le graphe), A range ; Alt+clic coupe un câble, Maj+Suppr enlève une carte en gardant le lien, C commente, B éteint, S écoute seule, F2 renomme, Maj+W/S/A/D aligne et Q redresse. Ctrl+G groupe. Tous les gestes : [graphes](doc:graphs#editing). Les contrôles natifs se glissent verticalement, Ctrl affine et Maj accélère ; molette ajuste, double-clic réinitialise. Les valeurs compatibles acceptent la saisie. Échap sort de la modulation/apprentissage armé.

Voir [espace de travail](doc:workspace), [graphes](doc:graphs) et [contrôleurs](doc:controllers).
