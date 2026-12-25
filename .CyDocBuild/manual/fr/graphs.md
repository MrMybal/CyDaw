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
sourceRevision: 31f4957bf0bd3992
---

## Vue d’ensemble {#overview}

Graphe montre les trajets audio, notes et contrôles dans un appareil. Les identifiants stables de nœuds, ports et paramètres relient bouton, automation, modulation et publication hôte. Ajouter une prise, publier un paramètre et dessiner un contrôle sont des décisions distinctes.


~~~image
{"id": "figure-graph", "src": "assets/graph-fr.png", "alt": "Vue du graphe d'un instrument natif et de ses connexions typées.", "title": "Vue du graphe d'un instrument natif et de ses connexions typées.", "controls": "minimal"}
~~~

*Vue du graphe d'un instrument natif et de ses connexions typées.*


## Construire et naviguer {#editing}
Ajouter depuis l'arbre, Tab/recherche ou double-clic. Relier sortie/entrée du bon type : le fil est attrapé par la prise la plus proche qui l'accepte, ou lâché sur une carte il trouve sa prise. Une entrée ne garde qu'un câble : le nouveau remplace l'ancien. Audio, MIDI, Value, Trigger, Transport et Analysis transportent des données différentes : vérifier canaux et sens, pas seulement la couleur. Un son tiré vers une prise de contrôle reçoit de lui-même le nœud qui le convertit. Enlever un mauvais trajet au lieu d'accumuler les compensations.

| Geste | Résultat |
| --- | --- |
| Lâcher un câble dans le vide | Chercher parmi les nœuds qui l'acceptent ; celui choisi est relié. |
| Glisser une carte sur un câble | Elle s'y insère. |
| Clic droit sur un câble | Y insérer un nœud, l'écouter, le redresser, le couper. |
| Glisser un câble / double-clic dessus | Le courber par un point / ajouter un point ; double-clic sur un point : l'enlever. |
| Glisser une prise d'entrée reliée | Reprendre le bout du câble. |
| Ctrl+glisser une prise / Alt+clic | Déplacer tous ses câbles / les couper. |
| Maj+Suppr | Supprimer la carte en gardant le lien. |
| Ctrl+C, X, V, D | Copier, couper, coller (aussi dans un autre graphe), dupliquer. |
| Maj+W, S, A, D / Q | Aligner en haut, en bas, à gauche, à droite / redresser les câbles. |
| C | Commentaire autour des cartes choisies ; glisser son titre les emporte. |
| B / S / F2 | Éteindre la carte / l'écouter seule / la renommer. |
| Ctrl+F | Trouver une carte par son nom, son genre, un réglage, un commentaire ou le nom d'un câble. |
| P | Garder en vue le signal de la prise ou du câble pointé. |
| N | Dire un câble par un nom, sans ligne. |
| A | Ranger les cartes choisies, ou toutes, selon le signal. |
| Ctrl+Maj+G | Faire une fonction des cartes choisies. |

Le bouton clavier de la barre du graphe rappelle tous ces gestes. Chacun s'annule en un pas avec Ctrl+Z.

Déplacer/zoomer le canevas, cadrer, et ranger avec A les cartes choisies ou tout le graphe. Détails suit la sélection. Entrer dans un graphe imbriqué puis revenir par fil d'Ariane/retour ou Échap. Ctrl+G groupe les cartes ; contrôler les frontières créées.

La recherche (Tab) se fait au clavier seul : les nœuds qui conviennent au câble en main et ceux que vous utilisez le plus viennent d'abord, les flèches parcourent l'arbre, des initiales suffisent (« mr » pour Map Range), Entrée pose le nœud. Dans Ctrl+F, Entrée passe à la carte suivante, Échap ramène où vous étiez, la croix reste sur place.

## Lire un graphe {#reading}
La couleur d'un en-tête est la famille de la carte ; la forme et la couleur d'une prise sont son genre de signal : ronde pour l'audio (un anneau en stéréo), carrée pour le MIDI, un losange pour une valeur, un triangle pour le transport. Les petites opérations (addition, multiplication, bornes…) sont des cartes compactes qui montrent leur signe.

Une entrée sans câble montre la valeur qu'elle prend : la glisser, ou cliquer pour en écrire une autre. Quand un câble est pointé ou une carte choisie, les câbles qui la concernent ressortent et les autres s'effacent.

Une carte où rien n'arrive le dit juste au-dessus d'elle, comme celle qui ne mène nulle part ; dans une chaîne inachevée, seule la carte où elle commence ou s'arrête le dit. Ni l'une ni l'autre n'est une erreur.

Un long câble peut se dire par un nom (N) : le nom est écrit à ses deux bouts et aucune ligne ne traverse le graphe. Un double-clic sur un nom mène à l'autre bout.

## Voir un signal {#probes}
Pendant la lecture, laisser le pointeur sur une prise ou un câble : un son montre son niveau et son onde, une valeur son chiffre et ses dernières secondes, le MIDI ses dernières notes. P garde cette lecture en vue à côté de la prise ; la glisser où elle ne gêne pas, P de nouveau ou sa croix pour l'enlever. Les sondes sont gardées avec le périphérique et ne changent rien au son.

Dans un instrument, une carte calculée séparément pour chaque note n'a pas un seul signal à montrer : la sonde le dit. La lire après le mélange des voix.

## Fonctions {#functions}
Une fonction est un groupe de cartes gardé sous un nom, utilisé où l'on veut, chaque utilisation étant les mêmes cartes. Choisir les cartes et faire Ctrl+Maj+G. La fonction est gardée dans la bibliothèque et se trouve sous Fonctions dans la recherche de nœuds, pour tous les graphes et tous les projets.

Un double-clic l'ouvre sur place ; le fil d'Ariane, ou Échap, ramène. Un bandeau dit combien d'utilisations changent avec elle. **Faire de celle-ci la sienne** détache celle que vous avez ouverte : elle garde ses cartes et ne suit plus les autres. L'onglet E/S nomme ce que la fonction reçoit et donne, ajoute des prises et les met en ordre.

Un projet garde sa propre copie des fonctions qu'il utilise : il s'ouvre et sonne pareil quoi que soit devenue la bibliothèque. Quand les deux diffèrent, choisir entre **Mettre à jour la bibliothèque** et **Reprendre celle de la bibliothèque**.

## Modifier pendant la lecture {#live}
Le graphe se modifie sans arrêter le son. Un câble ajouté, coupé ou déplacé passe en fondu de 20 ms ; ce qui n'a pas changé continue, avec ses échos, ses enveloppes et ses notes tenues. Si un changement rend le graphe impossible à jouer, le son d'avant continue : la carte en cause est entourée de rouge et la barre dit pourquoi. Une carte entourée d'orange ne fait pas d'erreur, mais plus rien n'arrive à la sortie.

Le niveau s'affiche sur le câble survolé et sur ceux des cartes choisies. Écouter seule (S) fait sortir le son d'une carte ; un export, lui, contient toujours le graphe entier.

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
