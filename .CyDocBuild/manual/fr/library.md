---
id: library
title: Bibliothèque sonore et banques d’usine
description: Trouver des sons, installer des banques et gérer les favoris.
order: 30
kind: guide
previous: welcome
next: resynthesis
section: Manuel / Instruments et effets
parent: devices
sourceRevision: 56f3698116858b84
---

## Vue d’ensemble {#overview}

Le Navigateur réunit dossiers personnels et banques installées. Samples, Instruments et Périphériques sont des recherches différentes. Ajouter un dossier indexe ses fichiers sans forcément les copier au projet. Téléchargements, cache et sources ont des durées de vie distinctes.


~~~image
{"id": "figure-studio", "src": "assets/studio-fr.png", "alt": "Navigateur et grande bibliothèque aident à choisir la bonne destination du son.", "title": "Navigateur et grande bibliothèque aident à choisir la bonne destination du son.", "controls": "minimal"}
~~~

*Navigateur et grande bibliothèque aident à choisir la bonne destination du son.*


## Chercher et classer {#search}
Ajouter les sources par le menu dossier. Filtrer famille, catégorie, instrument, banque et texte ; trier et marquer les favoris. L'analyse prépare en arrière-plan durée, niveaux, onde, tempo/tonalité si pertinents et cache les fichiers inchangés. Un scan incomplet ne prouve pas une disparition. Une catégorie choisie par l'utilisateur prime les règles de noms/dossiers.

Écouter puis glisser vers clip audio, sampler, platine ou emplacement Fonderie/Cinéma voulu. Un enregistrement sur piste audio n'est pas un instrument échantillonné accordé. Les notes d'instruments peuvent utiliser leurs métadonnées plutôt que détecter un tempo de morceau.

## Banques et recherche sémantique {#banks}
Options > Banques de sons affiche disponibilité, téléchargements et sources/licences. Télécharger avant d'utiliser les instruments échantillonnés. Une carte sans média ne sonne pas. Distinguer archives/caches et sources déjà utilisées par un projet.

La recherche sémantique facultative utilise un modèle audio/texte via le compagnon Python pour descriptions et similarité. CLAP désigne ici le modèle audio-langage, pas le format plugin. Sans lui la recherche nom/catégorie reste disponible. Installer modèle/dépendances par les réglages et lire les informations ; qualité liée au modèle et aux sons indexés.

Dans Options > Recherche sémantique des sons, actualiser le **catalogue partagé
CyModelHub** ou chercher par nom, dépôt ou fichier. Choisir une entrée compatible :
CyDaw contrôle révision CLAP, format, architecture, fichiers requis, tailles et
empreintes avant de charger son dossier partagé. Les autres familles de modèles
peuvent être listées mais ne sont pas chargées par le moteur CLAP.

Si le service est indisponible, installer [le setup officiel de CyModelHub](https://github.com/MrMybal/CyModelHub/releases/latest).
Le client le retrouve et le démarre au besoin. Le chemin facultatif de
CyModelHubService est conservé dans les réglages de recherche existants ; un
champ vide permet aussi d'utiliser `CYMODELHUB_SERVICE`. L'acquisition passe par
le Hub et rejoint une installation déjà en cours. « Depuis un dossier »
enregistre ce dossier sur place, sans copie. L'acceptation de licence reste
nécessaire lorsqu'elle est indiquée.

Les poids partagés restent en lecture seule et doivent rester disponibles pour
les autres applications. CyDaw laisse le service actif à sa fermeture et ne
supprime pas ces fichiers. Les anciennes installations privées de CyDaw restent
utilisables. Python, PyTorch et Transformers s'installent toujours séparément
dans les réglages du compagnon.

## Conserver les médias {#media}
Déplacer/supprimer une source peut casser les projets/appareils qui la référencent. Garder les fichiers ou relier ce qui est possible puis rouvrir pour vérifier. Chaque banque garde sa licence ; un graphe peut lister les fichiers externes plutôt que les inclure. Consulter les notices avant redistribution d'échantillons ou ressources de plugin.

Voir [sampler](doc:sampler), [recréation sonore](doc:resynthesis) et [portabilité](doc:import-export).
