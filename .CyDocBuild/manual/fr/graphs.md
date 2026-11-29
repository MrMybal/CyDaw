---
id: graphs
title: Graphes, ports typés et valeurs exposées
description: Relier les ports typés et exposer des valeurs comme réglages.
parent: workshop
order: 24
kind: guide
previous: workshop
next: interface-design
section: Manuel / Créer des périphériques
sourceRevision: b27d3c38e31b8282
---

## Vue d’ensemble {#overview}

Graphe montre les trajets audio, notes et contrôles dans un appareil. Les identifiants stables de nœuds, ports et paramètres relient bouton, automation, modulation et publication hôte. Ajouter une prise, publier un paramètre et dessiner un contrôle sont des décisions distinctes.


~~~image
{"id": "figure-graph", "src": "assets/graph-fr.png", "alt": "Vue du graphe d'un instrument natif et de ses connexions typées.", "title": "Vue du graphe d'un instrument natif et de ses connexions typées.", "controls": "minimal"}
~~~

*Vue du graphe d'un instrument natif et de ses connexions typées.*


## Construire et naviguer {#editing}
Ajouter depuis l'arbre, Tab/recherche ou double-clic. Lâcher un câble dans le vide peut chercher les nœuds compatibles. Relier sortie/entrée du bon type. Audio, MIDI, Value, Trigger, Transport et Analysis transportent des données différentes : vérifier canaux et sens, pas seulement la couleur. Convertir explicitement quand nécessaire. Enlever un mauvais trajet au lieu d'accumuler les compensations.

Déplacer/zoomer le canevas, cadrer et ranger par les outils. Détails suit la sélection. Entrer dans un graphe imbriqué puis revenir par fil d'Ariane/retour ou Échap. Ctrl+G groupe les cartes ; contrôler les frontières créées.

## Construire l'interface du graphe {#exposure}
Dans Détails, Exposer règle la présence d'une valeur/prise à la frontière. Ajouter ses E/S typées, nommées et classées plutôt que tout exposer. Create Input promeut une valeur en entrée externe et la relie. Create Variable crée une constante locale nommée qui garde valeur, unité et plage. Débrancher une entrée occupée avant promotion.

Une prise CyDAW n'est pas forcément un paramètre de l'hôte plugin. Choisir séparément Panneau/visibilité hôte et lier le contrôle dessiné au bon ID publié. Renommer l'affichage ne doit pas changer l'identité utilisée par l'automation.

## Sauver, presets et frontières {#presets}
Enregistrer l'appareil réutilisable avec nom/catégorie. Un programme capture les valeurs actuelles sous un nom ; remplacer/renommer/réordonner/supprimer volontairement. Les modules imbriqués ont leur banque. Valeurs de la piste et défauts de la définition ont des portées distinctes : tester aussi une nouvelle instance.

La validation contrôle câblage, types et export. Compiler ne prouve pas un son utile : tester silence, note-off, bypass et fin. Certains usages de contrôles multiples/frontières fonctionnent dans CyDAW mais demandent un adaptateur d'export.

Voir [Atelier](doc:workshop), [design d'interface](doc:interface-design) et [référence des nœuds](doc:reference-nodes).

## Suivre un trajet de signal {#signal-example}

Exemple pédagogique simplifié : MIDI → instrument → audio → gain → sortie. La branche de niveau transporte une valeur. Il explique les types de connexions ; il ne charge ni ne joue un appareil dans CyDaw.

Sélectionnez un nœud pour lire son rôle et ouvrir le guide associé. La **vue textuelle** liste les ports et connexions et permet de chercher un nœud. Activez **Explorer le graphe** pour déplacer/zoomer ; les flèches déplacent, +/− zooment, Début cadre et Échap quitte l’exploration. L’agrandissement reste dans la fenêtre du manuel.

~~~graph
{
  "id": "example-signal-chain",
  "title": "Des notes au son",
  "controls": "minimal",
  "nodes": [
    {
      "id": "note-source",
      "title": "Notes MIDI",
      "description": "Le clip fournit notes, vélocités et fins de notes ; aucun audio.",
      "x": 0,
      "y": 0,
      "inputs": [],
      "outputs": [
        {
          "id": "midi",
          "label": "MIDI",
          "type": "data"
        }
      ],
      "link": "doc:midi"
    },
    {
      "id": "instrument",
      "title": "Instrument",
      "description": "Transforme les notes en audio. Vérifier son preset et sa tessiture.",
      "x": 310,
      "y": 0,
      "inputs": [
        {
          "id": "midi",
          "label": "MIDI",
          "type": "data"
        }
      ],
      "outputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        }
      ],
      "link": "doc:synths"
    },
    {
      "id": "gain",
      "title": "Gain",
      "description": "Reçoit l’audio et une valeur de niveau ; une valeur nulle peut rendre la chaîne muette.",
      "x": 620,
      "y": 0,
      "inputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        },
        {
          "id": "amount",
          "label": "Valeur",
          "type": "float"
        }
      ],
      "outputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        }
      ],
      "link": "doc:mixing"
    },
    {
      "id": "output",
      "title": "Sortie",
      "description": "Envoie l’audio vers la suite du routage, puis la sortie matérielle choisie.",
      "x": 930,
      "y": 0,
      "inputs": [
        {
          "id": "audio",
          "label": "Audio",
          "type": "data"
        }
      ],
      "outputs": [],
      "link": "doc:setup#device"
    },
    {
      "id": "level",
      "title": "Réglage de niveau",
      "description": "Fournit une valeur de contrôle, pas des notes ni un signal audio.",
      "x": 310,
      "y": 200,
      "inputs": [],
      "outputs": [
        {
          "id": "value",
          "label": "Valeur",
          "type": "float"
        }
      ],
      "link": "doc:graphs#exposure"
    }
  ],
  "links": [
    {
      "from": [
        "note-source",
        "midi"
      ],
      "to": [
        "instrument",
        "midi"
      ]
    },
    {
      "from": [
        "instrument",
        "audio"
      ],
      "to": [
        "gain",
        "audio"
      ]
    },
    {
      "from": [
        "gain",
        "audio"
      ],
      "to": [
        "output",
        "audio"
      ]
    },
    {
      "from": [
        "level",
        "value"
      ],
      "to": [
        "gain",
        "amount"
      ]
    }
  ]
}
~~~

**À vérifier dans votre appareil :** chaque sortie rejoint une entrée compatible ; le gain est non nul ; la sortie audio est reliée. Si les notes arrivent sans audio, vérifier l’instrument avant le routage matériel. Voir [aucun son](doc:troubleshooting#silence).
