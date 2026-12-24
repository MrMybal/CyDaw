---
id: library
title: Bibliothèque sonore et banques d’usine
description: Trouver, écouter et charger sons, instruments, préréglages, effets et modèles de sons.
order: 30
kind: guide
previous: welcome
next: resynthesis
section: Manuel / Instruments et effets
parent: devices
sourceRevision: a744770de9c56c8e
---

## Vue d’ensemble {#overview}

Une seule bibliothèque réunit tout ce qui se parcourt : sons, instruments, préréglages, effets, modèles de sons, projets modèles et banques. Elle a trois formes, avec le même contenu et les mêmes gestes. F9 l'ouvre en grand ; le Navigateur, à droite du Studio, est la même bibliothèque en étroit ; les boutons +, les pads et les conteneurs ouvrent une petite liste réduite à ce qui peut aller là. La grande fenêtre et le Navigateur partagent l'endroit, la recherche et l'élément choisi : passer de l'une à l'autre ne fait rien perdre.

L'arbre, à gauche, dit où l'on est : Favoris, Récents, Tout, puis chaque sorte avec ses catégories et leurs nombres, et ce qui est sur le disque (banques et dossiers personnels). La liste est au milieu. Le volet de droite décrit l'élément choisi : aperçu, catégorie, origine, auteur, licence, état, et un bouton qui dit exactement ce que le chargement fera.

Ajouter un dossier indexe ses fichiers sans forcément les copier au projet. Téléchargements, cache et sources ont des durées de vie distinctes.


~~~image
{"id": "figure-studio", "src": "assets/studio-fr.png", "alt": "Navigateur et grande bibliothèque aident à choisir la bonne destination du son.", "title": "Navigateur et grande bibliothèque aident à choisir la bonne destination du son.", "controls": "minimal"}
~~~

*Navigateur et grande bibliothèque aident à choisir la bonne destination du son.*


## Chercher et classer {#search}
Le champ de recherche cherche à l'endroit montré. Depuis Tout, il cherche dans toutes les sortes à la fois et groupe les réponses ; « tout voir » ouvre un groupe. Les boutons au-dessus de la liste ajoutent des filtres, plusieurs valeurs à la fois : origine, instrument, type, tonalité, tempo et durée pour les sons, origine ou appareil ailleurs. « Installés seulement » cache ce qui reste à télécharger. Quand rien ne correspond, un bouton efface la recherche et les filtres. L'étoile marque un favori de n'importe quelle sorte.

Ajouter un dossier de sons se fait en bas de l'arbre. L'analyse prépare en arrière-plan durée, niveaux, onde, tempo/tonalité si pertinents et cache les fichiers inchangés. Un scan incomplet ne prouve pas une disparition. Une catégorie choisie par l'utilisateur prime les règles de noms/dossiers.

## Écouter puis charger {#listen}
Un clic choisit et fait entendre : un son tel quel, ou au tempo du projet si c'est une boucle ; un instrument, un préréglage ou un modèle de son par une courte phrase, une note ou un accord ; un effet sur un son d'essai ou sur le dernier son écouté. Le projet, son historique d'annulation et le transport ne changent pas. Les plugins externes, les projets modèles et les assemblages d'instruments s'écoutent une fois chargés. Les flèches parcourent la liste. « Écouter en cliquant » se décoche en bas.

Un double-clic, ou Entrée, charge là où la ligne du bas le dit. Sur une piste instrument, un instrument prend la place de celui qui joue, et les effets et les clips restent ; « Sur une nouvelle piste » est le deuxième bouton. Clic droit pour toutes les actions possibles, ou glisser l'élément sur une piste, ses périphériques, un slot du lanceur ou un pad. Un son va aussi vers un clip audio, un sampler, une platine ou un emplacement Fonderie/Cinéma. Un enregistrement sur piste audio n'est pas un instrument échantillonné accordé. Les notes d'instruments peuvent utiliser leurs métadonnées plutôt que détecter un tempo de morceau.

## Banques et recherche sémantique {#banks}
« Banques de sons », dans l'arbre ou dans Options, liste les banques avec leur auteur, licence, provenance, taille et état, et en télécharge ou en supprime une. Un élément absent montre dans la liste la taille à récupérer ; sa licence s'affiche à côté du bouton, et rien ne se télécharge sans un clic. Une carte sans média ne sonne pas. Distinguer archives/caches et sources déjà utilisées par un projet.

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
