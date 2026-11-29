---
id: welcome
title: Bienvenue et premier projet
description: Produire un premier son et choisir un espace de travail.
section: Manuel / Bien démarrer
order: 0
kind: guide
previous:
next: setup
sourceRevision: abd578f1081c4540
---

## Vue d’ensemble {#overview}

CyDAW réunit studio musical, table DJ, éditeur de sons multipiste, espace son à l'image, éditeur de traitements et atelier de plugins. Ce manuel hors ligne décrit l'interface V2 distribuée. Sa langue initiale est l'anglais ; choisir Français en haut retrouve les mêmes sujets en gardant la section courante. Cela ne change pas la langue de l'application.


~~~image
{"id": "figure-startup", "src": "assets/startup-fr.svg", "alt": "Du choix de la carte son au projet enregistré et au mix exporté.", "title": "Du choix de la carte son au projet enregistré et au mix exporté.", "controls": "minimal"}
~~~

*Du choix de la carte son au projet enregistré et au mix exporté.*


## Choisir un parcours {#learning-paths}

Commencez par le résultat recherché. Les liens **Précédent/Suivant** suivent le parcours du sujet ; le fil d’Ariane indique sa place dans l’arbre.

| Votre objectif | Parcours conseillé |
| --- | --- |
| Faire un premier morceau | [Réglages](doc:setup) → [Espace de travail](doc:workspace) → [Studio](doc:studio) → [Rendu audio](doc:import-export#render) |
| Choisir ou créer un son | [Périphériques](doc:devices) → [Synthés](doc:synths) ou [Sampler](doc:sampler) → [Effets](doc:studio-effects) |
| Jouer ou monter autrement | [Mix DJ](doc:dj), [Fonderie](doc:foundry), [Cinéma](doc:cinema) ou [Traitements](doc:processing) |
| Créer un périphérique réutilisable | [Atelier Plugin](doc:workshop) → [Graphes](doc:graphs) → [Interface](doc:interface-design) → [Formats et export](doc:plugin-formats) |
| Relier des outils ou utiliser l’assistant | [Contrôleurs](doc:controllers) → [Synchronisation](doc:sync) → [Assistant et MCP](doc:mcp) |
| Résoudre un problème précis | [Dépannage par symptôme](doc:troubleshooting) ; [raccourcis](doc:shortcuts) et [glossaire](doc:glossary) en complément |

## Lire, rechercher et naviguer {#reading}
Ouvrir Aide > Manuel utilisateur ou Ctrl+F1. CyDAW ouvre le lecteur CyDoc installé comme fichier local dans le navigateur par défaut. Conserver le dossier Documentation complet à côté de l'exécutable ; aucun serveur, CDN ou accès Internet n'est nécessaire.

Utiliser l’arborescence des sujets, le plan de page et la recherche globale en haut (Ctrl+K). Elle couvre texte, code et symboles ; des filtres de contenu/langage et une tolérance aux fautes sont proposés. Les accents français sont facultatifs. Le sélecteur de langue conserve la page et les identifiants communs de section. Le manuel complet est disponible en anglais et en français.

Précédent/Suivant du navigateur et les outils CyDoc conservent navigation et positions. Mon espace garde favoris, pages récentes et notes privées localement ; Reprendre ma lecture retrouve une position enregistrée. Exporter ces données pour les sauvegarder. La politique de stockage du navigateur peut limiter leur persistance. L’aide contextuelle vise la page ou section demandée ; Reprendre ma lecture dans Mon espace retrouve une lecture enregistrée.

Les images ont des commandes épurées visibles au survol ou au focus : agrandir dans la même fenêtre de documentation, zoomer avec molette/boutons, glisser pour déplacer et double-cliquer pour recentrer. Échap réduit une image agrandie. Les commandes tactiles restent visibles et permettent déplacement/pincement. Employer le zoom du navigateur et le menu de thème pour le confort de lecture. Ces touches appartiennent au navigateur ; projet et transport du DAW restent séparés.


Les résultats de recherche peuvent mener directement à la rubrique correspondante. Les schémas compilés proposent **Agrandir le schéma** et une explication textuelle. Dans le [graphe pédagogique](doc:graphs#signal-example), la molette fait défiler la page ; **Explorer le graphe** active le déplacement et le zoom. Sa vue textuelle permet aussi de rechercher un nœud et de rejoindre sa documentation. Ces exemples illustrent les trajets sans modifier votre projet.

## Produire un premier son {#first-project}

**Objectif :** créer une phrase MIDI, l’écouter et enregistrer le projet éditable. **Pré-requis :** CyDaw lancé, une sortie audio disponible et le volume modéré. Un synthé natif ne demande aucune banque téléchargée.

~~~steps
{
  "items": [
    {
      "title": "Régler la sortie",
      "body": "Dans **Options > Réglages audio**, choisir la carte et les canaux reliés aux enceintes.",
      "result": "La carte et la paire de sortie souhaitées sont sélectionnées.",
      "troubleshooting": "En cas de doute, suivre [carte, fréquence et tampon](doc:setup#device)."
    },
    {
      "title": "Créer la source sonore",
      "body": "Dans Studio, créer une piste MIDI et y charger **Opale**.",
      "result": "La piste possède un instrument dans sa chaîne Périphériques.",
      "troubleshooting": "Un clip de notes sans instrument reste muet ; voir les [périphériques](doc:devices)."
    },
    {
      "title": "Écrire et écouter",
      "body": "Double-cliquer une zone vide de la piste MIDI, ouvrir le clip, dessiner quelques notes puis appuyer sur **Espace**.",
      "result": "Le curseur avance, les vumètres réagissent et la phrase est audible.",
      "troubleshooting": "Si les vumètres bougent sans son, suivre le [diagnostic du silence](doc:troubleshooting#silence). Vérifier aussi que le transport lit l’Arrangement."
    },
    {
      "title": "Enregistrer puis livrer",
      "body": "Arrêter la lecture et utiliser **Ctrl+S**. Pour obtenir un fichier audio, suivre ensuite le [rendu](doc:import-export#render).",
      "result": "Le projet enregistré conserve pistes, notes et réglages. Le rendu produit un fichier audio distinct.",
      "troubleshooting": "Réouvrir le projet permet de vérifier sa sauvegarde ; garder ses médias externes avec lui."
    }
  ]
}
~~~

## Choisir son mode {#modes}
| Mode | Utilisation |
| --- | --- |
| [Studio](doc:studio) | Arranger des pistes ou lancer clips et scènes. |
| [Mix DJ](doc:dj) | Mélanger des morceaux sur deux ou quatre platines. |
| [Fonderie](doc:foundry) | Couper, réparer et assembler des fichiers son. |
| [Cinéma](doc:cinema) | Placer les sons à l'image, avec une vidéo facultative. |
| [Traitements](doc:processing) | Créer et essayer des opérations audio ou sur les notes. |
| [Atelier Plugin](doc:workshop) | Construire des graphes et interfaces VST3, CLAP ou LV2. |

Chaque mode possède son contexte. Vérifier le mode actif avant Enregistrer, Annuler ou le transport. Les modules natifs gardent des noms anglais même dans l'interface française ; les deux langues du manuel décrivent les mêmes réglages.

Continuer avec les [réglages audio](doc:setup), [l'espace de travail](doc:workspace) ou le [Studio](doc:studio).
