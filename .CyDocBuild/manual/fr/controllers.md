---
id: controllers
title: Contrôleurs MIDI, OSC et matériels
description: Apprendre les commandes matérielles et configurer leur retour.
order: 28
kind: guide
previous: welcome
next: sync
section: Manuel / Connexions et assistance
sourceRevision: aa2fae59b0f622e5
---

## Vue d’ensemble {#overview}

CTRL ou Options > Contrôleurs et entrées ouvre les appareils. Un périphérique identifie le matériel ; ses règles transforment les contrôles vers les cibles CyDAW. Ce n'est pas simplement activer les notes d'une piste. L'apprentissage part du matériel ou d'un contrôle logiciel encadré.


~~~image
{"id": "figure-automation", "src": "assets/automation-fr.svg", "alt": "Une règle matérielle change un paramètre, aussi accessible à automation et modulation.", "title": "Une règle matérielle change un paramètre, aussi accessible à automation et modulation.", "controls": "minimal"}
~~~

*Une règle matérielle change un paramètre, aussi accessible à automation et modulation.*


La même fenêtre rassemble **Périphériques**, **Matériel détecté**, **Toutes les assignations** et **Clavier musical**. Activer les ports MIDI physiques dans Matériel détecté. Clavier musical réunit activation du jeu, octave, vélocité, aperçu des touches et **Créer un contrôleur clavier** pour personnaliser ses règles. Le clic droit sur l’icône clavier du transport ouvre cet onglet. Les réglages audio contiennent désormais seulement le périphérique audio et le routage de la carte, avec un bouton vers Contrôleurs et entrées.

## Créer et apprendre {#learn}
Ajouter un appareil puis bouger un contrôle pour identifier l'entrée, ou la choisir. MIDI, clavier, plugin manette et points OSC sont distincts. Pour OSC créer le point UDP et ses hôte/ports de retour : ce sont des contrôles, pas un flux audio.

Activer Apprendre dans les règles et bouger les contrôles. Nommer la règle, choisir potard/fader/encodeur/bouton/bascule/pad/axe. Notes permet à l'entrée MIDI de jouer aussi l'instrument sélectionné. Retour choisit LED, fader motorisé, état de tablette ou retour manette géré.

## Transformer et assigner {#rules}
Plage d'entrée, inversion, courbe, décodage relatif, bascule, seuil, zone morte, pas et plage de sortie s'appliquent dans l'ordre ; le retour inverse ce qui est géré. Choisir le bon codage d'encodeur. Ajouter une ou plusieurs cibles par recherche ou Clic cible. Régler plage et reprise pour rattraper la valeur sans saut.

Adresses MIDI : cc/canal/numéro, note/canal/note, pb/canal, at/canal, pc/canal/programme. Le clavier utilise key/Nom ; OSC son adresse reçue. Le moniteur distingue absence d'événements et mauvaise liaison.

## Valeurs fines {#fine}
Certains contrôles disent plus de 128 valeurs, en plusieurs messages : une paire de contrôleurs (14 bits), un NRPN, un RPN, un message exclusif du constructeur. Apprendre les reconnaît : bougez le contrôle, la règle prend l'ensemble, jamais une moitié. Le retour repart de la même façon. Les encodeurs qui envoient des crans se lisent en complément à deux, autour de 64 ou en bit de signe ; le codage peut aussi être reconnu quand l'encodeur tourne.

## Surfaces à faders motorisés {#surfaces}
Une surface qui parle le protocole **Mackie Control**, ou réglée pour le parler, s'utilise avec le profil **Mackie Control surface** (**Mackie Control extender** pour un module d'extension). Huit tranches montrent huit pistes ; plusieurs modules forment une seule rangée. Les faders sont les volumes et le master, et ne luttent jamais contre la main qui les touche. Les V-Pots sont les panoramiques ; PLUG-IN, EQ ou INSTRUMENT leur donnent les réglages des cartes de la piste sélectionnée, nommés sur les écrans. FLIP échange les deux. REC, SOLO, MUTE, SELECT, BANK, CHANNEL, le transport, CYCLE et la molette font ce qu'ils disent, avec leurs lumières ; les VU-mètres suivent les pistes. HUI n'est pas pris en charge.

## Profils et fichiers {#profiles}
Un profil est un contrôleur tout prêt : ses règles et ce qu'elles pilotent. Quand un appareil au nom connu est branché, CyDAW propose le profil ; il ne s'applique que si vous choisissez **Utiliser**. **Profils…** les liste tous. Livrés : surfaces Mackie Control, 8 potards + 8 faders, 16 pads qui lancent des scènes, encodeurs dans chaque mode relatif, et le 16n Faderbank d'après son guide publié. Le profil d'une marque n'est livré que si son constructeur publie ses messages ; le fichier cite le document.

Clic droit sur un périphérique pour le garder comme profil, ou l'exporter en fichier JSON lisible, avec ses règles et ses assignations. À l'import, les assignations vers des pistes absentes du projet sont laissées de côté et comptées. Un port débranché puis rebranché revient de lui-même, et l'appareil reçoit à nouveau ses lumières, ses faders et ses écrans.

Un synthé matériel joué par une piste, c'est autre chose : voir [synthés externes](doc:synths#external).

## MIDI direct et macros {#direct-midi}

Dans une règle, utiliser **+ Destination MIDI directe**, choisir CC, Note, Pitch bend ou Pression, puis régler canal et numéro. Les messages entrent dans le MIDI live de CyDAW ; sélectionner/armer la piste instrument et régler son entrée live comme d'habitude. Cela n'installe pas de port MIDI virtuel pour les autres logiciels.

Une macro est une règle avec plusieurs destinations. Par exemple, relier le stick gauche d'une manette au pitch bend et au CC 74, ainsi qu'à un paramètre de piste. Chaque destination possède sa propre plage de sortie ; les transformations précédentes sont communes. Clavier, MIDI, OSC et extensions d'application utilisent les mêmes règles. Ajouter **Courbe dessinée** aux modifications, déplacer ses 17 points ou double-cliquer pour retrouver une droite. La réponse est interpolée entre les points. Une courbe non monotone possède plusieurs inverses possibles ; le retour utilise son premier segment le plus proche.

Sous Windows, l'application de bureau capture clavier et souris avec un service Raw Input dédié quand CyDAW a le focus. Les touches musicales et les destinations MIDI assignées n'attendent pas une frame d'interface. La saisie de texte et les raccourcis Ctrl/Alt/Windows inhibent les contrôles clavier. Perte du focus, retrait d'un appareil, changement d'assignation et fermeture relâchent les notes tenues. Les claviers et souris sont actuellement regroupés dans une source par famille. Les autres plateformes conservent le repli clavier par l'UI ; les plugins exportés n'enregistrent pas cette capture de bureau.

Adresses souris : `button/left`, `button/right`, `button/middle`, `button/x1`, `button/x2`, position normalisée sur l'écran `axis/x`, `axis/y`, et molette relative `wheel`. Utiliser **Relatif** avec le codage complément à deux pour la molette. L'extension d'application XInput fournit chaque manette Xbox compatible connectée : sticks, gâchettes et boutons. Les autres matériels peuvent fournir leurs adresses via l'ABI publique d'extensions contrôleurs `.cyctl` ; les protocoles HID arbitraires ne sont pas décodés automatiquement.

La conversion MIDI s'exécute sur le thread d'entrée/fournisseur. Les commandes qui modifient le logiciel passent par le thread d'application et peuvent attendre s'il est occupé. Le callback audio n'exécute ni configuration de contrôleur ni commande d'interface. Définitions des contrôleurs, courbes et assignations MIDI globales sont sauvegardées dans les réglages de l'application ; les assignations DAW propres à un projet restent dans ce projet.

## Portée et sauvegarde {#scope}
Ctrl+M ou le menu de CTRL active l'apprentissage dans l'interface : cliquer un contrôle encadré puis bouger le matériel. Échap annule. Les cibles de piste/appareil suivent le projet ; transport, DJ, master et piste sélectionnée peuvent être globaux. Changer entrée/retour emporte les règles. Dupliquer pour un appareil similaire puis identifier sa nouvelle entrée.

Voir [MIDI](doc:setup#midi), [modulateurs](doc:modulators) et [synchronisation](doc:sync).
