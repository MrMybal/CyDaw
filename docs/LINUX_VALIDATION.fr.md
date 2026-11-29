<a id="cydaw-linux-et-setup-cyinstaller"></a>
# CyDaw 0.79.2 sous Linux

Cette Alpha cible **Ubuntu 24.04 x64**, une session X11/XWayland et OpenGL 3.3.
Les bibliothèques audio/vidéo restent fournies par la distribution.

<a id="deux-installeurs-distincts"></a>
## Installation

- **.deb** : `sudo apt install ./CyDaw-0.79.2-linux-x64.deb`. APT gère les dépendances et installe dans `/opt/mrmybal.cydaw`.
- **.run** : `chmod +x CyDaw-0.79.2-linux-x64-setup.run`, puis lancer ce fichier et choisir une destination vide.
- **Portable** : extraire entièrement `CyDaw-0.79.2-linux-x64-portable.zip` dans un dossier accessible en écriture, puis lancer `CyDaw`.

Aucun dépôt APT éditeur n’est ajouté. Pour le `.run` et le portable, les bibliothèques requises sont décrites dans `Runtime-dependencies.json`. Les outils du bureau se complètent au besoin avec `sudo apt install zenity xdg-utils pkexec`.

Le `.run` propose `~/.local/opt/CyDaw` pour l’utilisateur courant ou `/opt/CyDaw` pour la machine. Un autre dossier vide peut être choisi avec les permissions nécessaires. L’emplacement du `.deb` natif reste fixé par APT. Les copies gérées existantes, y compris `CyDaw-CyInstaller`, gardent leur chemin enregistré. Pour en déplacer une, sauvegarder réglages/projets/médias, fermer l’application, désinstaller en conservant configuration/données, puis réinstaller dans une destination vide avec la même portée. Ne jamais renommer son dossier ni réécrire ses reçus. Les paquets corrigés réutilisent les binaires applicatifs 0.79.2 validés.

## Données et mises à jour

Les installations conservent les réglages et documents utilisateur existants. Le portable conserve ses réglages, banques, caches et créations sous `UserData/`. Fermer CyDaw avant de déplacer tout son dossier.

**Aide → Rechercher les mises à jour** utilise le moteur de cette copie dans `_cyinstall/`. CyInstaller 0.1.0 fonctionne explicitement en mode **GitHub** : HTTPS et SHA-256, sans signature cryptographique éditeur ni clé de signature. Une mise à jour du `.deb` fait installer le fichier local vérifié par APT ; les changements système demandent les droits administrateur.

Enregistrer le travail avant d’accepter une mise à jour. Après relance, CyDaw confirme son démarrage. Un retour arrière est proposé lorsqu’un point valide est disponible. Ne pas modifier les reçus `_cyinstall`.

Les anciennes préparations **locales signées 0.79.1** exigent une migration explicite : sauvegarder les données, désinstaller en conservant réglages/données, puis utiliser le nouveau setup dans un dossier vide. Ne pas tenter une mise à jour ordinaire vers une politique plus faible.

## Aide et limites

**Ctrl+F1** ouvre le manuel anglais/français inclus dans `Documentation/Documentation.html`, sans serveur ni connexion. Commencer par la configuration audio/MIDI puis la page de dépannage.

Les vrais paquets et mises à jour sont vérifiés sous Ubuntu 24.04 WSL, avec Xvfb pour les tests graphiques. Les périphériques audio/MIDI physiques, les pilotes GPU réels, les autres distributions et les greffons Windows via Wine demandent leur propre validation.

<a id="compilation-native"></a>
La compilation et le paquetage sont décrits séparément dans le [guide développeur](https://github.com/MrMybal/CyDaw/blob/main/.cyinstaller/README.md). Le [bilan 0.79.1](https://github.com/MrMybal/CyDaw/blob/main/docs/LINUX_VALIDATION_REPORT.fr.md) reste un rapport historique.
