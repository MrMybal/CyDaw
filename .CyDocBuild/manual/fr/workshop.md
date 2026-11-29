---
id: workshop
title: Atelier Plugin : du graphe au périphérique
description: Transformer un graphe de traitement en plugin réutilisable.
order: 25
kind: guide
previous: welcome
next: graphs
section: Manuel / Créer des périphériques
sourceRevision: e619099495f2e526
---

## Vue d’ensemble {#overview}

Ouvrir Atelier Plugin en haut, par Affichage ou F7. C'est un espace de création séparé du Studio. Créer effet/instrument ou ouvrir un périphérique de graphe par son crayon. Un appareil lié à une piste s'écoute en édition ; un fichier de bibliothèque n'est pas automatiquement chaque instance des pistes.


~~~image
{"id": "figure-workshop", "src": "assets/workshop-fr.png", "alt": "Un graphe de compresseur dans l'Atelier Plugin.", "title": "Un graphe de compresseur dans l'Atelier Plugin.", "controls": "minimal"}
~~~

*Un graphe de compresseur dans l'Atelier Plugin.*


~~~image
{"id": "figure-graph-export", "src": "assets/graph-export-fr.svg", "alt": "Publication, interface et presets précèdent la compilation native.", "title": "Publication, interface et presets précèdent la compilation native.", "controls": "minimal"}
~~~

*Publication, interface et presets précèdent la compilation native.*


## Démarrer et écouter {#start}

**Objectif :** écouter un trajet minimal avant de concevoir l’interface. **Pré-requis :** sortie audio réglée et niveau piste/master modéré. Commencer par un effet de gain permet de vérifier le trajet sans banque sonore.

~~~steps
{
  "items": [
    {
      "title": "Choisir le rôle",
      "body": "Créer un effet pour traiter de l’audio ; choisir instrument pour transformer des notes MIDI en audio.",
      "result": "Le type choisi correspond à la source à tester.",
      "troubleshooting": "Voir le [trajet pédagogique](doc:graphs#signal-example) pour distinguer notes, audio et valeurs."
    },
    {
      "title": "Relier le minimum",
      "body": "Pour un effet, relier entrée audio → gain → sortie audio. Pour un instrument, relier MIDI → instrument → sortie audio.",
      "result": "Chaque sortie rejoint une entrée compatible ; le gain est non nul.",
      "troubleshooting": "Inspecter le type et le nombre de canaux des ports ; vérifier la sortie avant d’ajouter des modules."
    },
    {
      "title": "Écouter et comparer",
      "body": "Utiliser source de test, motif ou clavier du simulateur selon le rôle. Tester sur lie les changements à une piste compatible ; aucune piste détache ce lien.",
      "result": "L’effet laisse passer la source ou l’instrument produit du son ; arrêt des notes et bypass se comportent comme prévu.",
      "troubleshooting": "Comparer au trajet sans effet et suivre le [diagnostic du silence](doc:troubleshooting#silence). Un fichier de bibliothèque et les instances des pistes restent des objets distincts."
    }
  ]
}
~~~

## Définir le produit {#product}
Régler nom, auteur/fabricant, catégorie, description et identité stable. Définir E/S typées et seuls réglages utiles à l'utilisateur/hôte. Choisir des valeurs initiales musicales. Créer les programmes et tester leur rappel. Dessiner grande fenêtre et carte module ; un graphe nu avec paramètres publiés n'est pas encore une interface d'instrument conçue.

## Sauver et vérifier {#save}
Enregistrer dans Mes périphériques. Exporter CyDAW crée un instantané .cydawdevice éditable avec modules utilisés, interfaces, code et banques de presets. Il liste l'audio externe sans copier toutes les banques. L'autre poste demande schéma compatible et médias ; compiler son C++ demande son compilateur.

Vérifier avant compilation. Résoudre nœuds, frontières ou adaptateurs non gérés. La compilation native utilise sources/chaînes choisies et caches ; les effacer impose une nouvelle préparation. Compiler les cibles et examiner chaque résultat, puis tester dans un vrai hôte.

Voir [graphe](doc:graphs), [design d'interface](doc:interface-design) et [export formats/plateformes](doc:plugin-formats).
