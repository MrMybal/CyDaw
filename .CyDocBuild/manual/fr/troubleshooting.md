---
id: troubleshooting
title: Dépannage et limites actuelles
description: Résoudre l’absence de son, les médias manquants et les problèmes courants.
section: Manuel / Référence
order: 33
kind: guide
previous: welcome
next:
sourceRevision: 71f478f183cc3a82
---

## Vue d’ensemble {#overview}

Partir d'une petite session reproductible et changer un élément à la fois. Garder une copie intacte avant déplacement de médias, mise à jour de plugins ou nettoyage des caches. Un contrôle qui bouge ne prouve pas que l'audio atteint la bonne sortie.


| Symptôme | Premier contrôle | Correction et résultat attendu |
| --- | --- | --- |
| Aucun son | [Source, vumètres et sortie](doc:troubleshooting#silence) | Une source connue devient audible sur la paire voulue. |
| Craquements | [Tampon et charge](doc:troubleshooting#performance) | Le même passage joue sans coupure après le réglage. |
| Fichier ou banque absent | [Médias et dépendances](doc:troubleshooting#files) | Le projet réouvert retrouve ses sources. |
| Décalage entre outils | [Protocole et cible](doc:troubleshooting#sync) | Les transports suivent la même référence choisie. |
| Lecteur vide ou figure absente | [Manuel local](doc:troubleshooting#manual) | Les deux langues, les images et la recherche fonctionnent hors ligne. |

~~~image
{"id": "figure-signal-flow", "src": "assets/signal-flow-fr.svg", "alt": "Suivre tout le trajet pour diagnostiquer le silence.", "title": "Suivre tout le trajet pour diagnostiquer le silence.", "controls": "minimal"}
~~~

*Suivre tout le trajet pour diagnostiquer le silence.*


## Aucun son ou mauvaise sortie {#silence}


~~~diagram
{
  "type": "flow",
  "title": "Où le signal s’arrête-t-il ?",
  "description": "Suivre les vumètres depuis la piste jusqu’au master, puis vérifier la sortie physique. Corriger le premier étage sans signal avant de poursuivre.",
  "nodes": [
    {
      "id": "source",
      "label": "Source en lecture",
      "x": 20,
      "y": 10
    },
    {
      "id": "track",
      "label": "Vumètre de piste",
      "x": 20,
      "y": 150
    },
    {
      "id": "master",
      "label": "Vumètre master",
      "x": 20,
      "y": 290
    },
    {
      "id": "hardware",
      "label": "Carte et sortie physique",
      "x": 20,
      "y": 430
    }
  ],
  "edges": [
    {
      "from": "source",
      "to": "track",
      "label": "Clip / instrument"
    },
    {
      "from": "track",
      "to": "master",
      "label": "Routage / gain"
    },
    {
      "from": "master",
      "to": "hardware",
      "label": "Pilote / paire"
    }
  ]
}
~~~

~~~steps
{
  "items": [
    {
      "title": "Isoler la source",
      "body": "Lire un fichier audio connu sur une piste propre, sans effet. Vérifier que le transport lit la bonne source : Arrangement/Lanceur, platine, document Fonderie/Cinéma ou simulateur.",
      "result": "Le vumètre de piste réagit pendant la lecture.",
      "troubleshooting": "Si rien ne bouge, vérifier le clip et le transport. En MIDI, il faut un instrument, des notes dans sa tessiture et des vélocités non nulles."
    },
    {
      "title": "Suivre les vumètres",
      "body": "Suivre piste → bus/session → master commun. Vérifier faders, mute/solo, affectation du crossfader DJ et sortie de graphe. Bypasser les traitements suspects.",
      "result": "Le signal atteint le master sans écrêter.",
      "troubleshooting": "S’arrêter au premier étage muet ; vérifier câblage, canaux, gain et éventuelle entrée sidechain."
    },
    {
      "title": "Vérifier le matériel",
      "body": "Dans les réglages audio, confirmer carte et paire activée, puis contrôler le mixeur matériel et la sortie casque.",
      "result": "Le signal du master devient audible à faible volume sur la sortie voulue.",
      "troubleshooting": "Si le master réagit sans son, vérifier la paire physique, le volume matériel et le pilote avant de changer les notes."
    },
    {
      "title": "Réintroduire la chaîne",
      "body": "Rétablir les effets et routes un à un, puis enregistrer la correction.",
      "result": "La source reste audible après chaque ajout.",
      "troubleshooting": "Si le son disparaît, revenir au dernier élément ajouté et vérifier son entrée, son gain et son mélange sec/traité."
    }
  ]
}
~~~

## Craquements, lenteurs et charges {#performance}
Augmenter le tampon et comparer un projet minimal. Réduire voix, unisson, fins longues, suréchantillonnage, effets lourds et chargements simultanés inutiles. Attendre les analyses. Essayer seul un plugin suspect ; isolation et fenêtre peuvent consommer CPU/mémoire. Une faible cadence UI au repos n'est pas une coupure audio. Séparer changement de pilote et changement de projet pour identifier la cause.

## Médias, codecs et compagnon absents {#files}
Extraire tout le paquet avec DLL et ressources. Restaurer audio/edits/banques ou lire le rapport des manquants. Dans Cinéma, vidéo corrompue/non gérée ou DLL absente empêche le décodage ; tester un fichier connu et lire l'erreur. Le curseur peut aussi être hors du plan malgré un décodeur valide.

Pour sémantique/analyse sonore vérifier Python configuré et dépendances facultatives. La recherche ordinaire et la synthèse n'exigent pas le compagnon. Compiler plugins/composants demande outils et sources ; le seul exécutable n'est pas le SDK de développement.

## Synchro, plugins et signalement {#sync}
Accorder protocole, sens, point, cible, cadence et offset des deux logiciels. Link partage phase/tempo, pas position de film. Le transport ne transmet pas l'audio et ne verrouille pas les cartes à l'échantillon. Garder bundles/ressources et consulter diagnostics scanner/worker/compilation ; tester une instance neuve.

Un signalement utile indique version, Windows/backend, fréquence/tampon, mode, étapes, attendu/obtenu et petit exemple partageable. Vérifier chemins et contenu personnel avant de joindre capture/logs. Dire si cela survient sans plugins externes. Les limites Alpha et le test de tempo JSFX non résolu sont dans [formats plugin](doc:plugin-formats#limits).

Voir [réglages](doc:setup), [médias](doc:import-export) et [synchronisation](doc:sync).

## Le manuel ne s’ouvre pas correctement {#manual}

Ouvrir **Aide > Manuel utilisateur** ou **Ctrl+F1**. Si le lecteur est vide ou si une figure manque, restaurer le dossier **Documentation** complet correspondant à la version installée, à côté de l’exécutable. Garder **Documentation.html** et **DocData** ensemble, puis rouvrir le manuel. Aucun serveur n’est nécessaire.

Si une recherche ne trouve rien, effacer la requête et les filtres de langue/contenu, puis chercher un terme simple. Changer de langue sur une rubrique connue doit conserver le sujet et son ancre. Si les notes ou marque-pages disparaissent, vérifier les règles de stockage du navigateur et sauvegarder les données via **Mon espace** ; une copie différente du manuel peut utiliser un autre emplacement de stockage.

**Résultat attendu :** une page et son image s’affichent dans chaque langue ; la recherche rejoint une rubrique et le bouton d’aide rouvre le lecteur local.
