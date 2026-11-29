# CyDaw Linux et setup CyInstaller

L'interface CyDaw 2 utilise GLFW/X11 et OpenGL 3.3 sous Linux, avec les mêmes
modules CyUI 1.3.0, moteur audio, assistant MCP et client CyModelHub que Windows.
Windows conserve son hôte Win32/Direct3D 11 et son manifeste d'installation.

Le premier paquet Linux cible **Ubuntu 24.04 x64**. Les bibliothèques système
restent gérées par la distribution. Installer ses dépendances d'exécution :

```sh
sudo apt-get install libglfw3 libgl1 libasound2t64 libjack-jackd2-0 \
  libavformat60 libavcodec60 libavutil58 libswscale7 libswresample4 \
  libcurl4t64 libssl3t64 libfontconfig1 libgtk-3-0t64 zenity xdg-utils
```

Le pilote graphique doit fournir OpenGL 3.3. XWayland permet d'utiliser le
backend X11 dans une session Wayland. Les chemins partagés CyModelHub sont lus
sur place ; les fichiers du catalogue ne sont pas copiés dans l'installation.

## Compilation native

Installer CMake 3.24+, Ninja, GCC avec C++20, Python 3.12 et les paquets `-dev`
correspondants aux dépendances ci-dessus. Le preset `desktop-linux` construit
maintenant l'interface, le worker et le CLI. Fournir les chemins de CyAudioCore
et CyDSP comme pour les builds Windows. CyUI conserve son mécanisme
FetchContent et sa révision `1e9ed1f5fb6981fb54644184766c44a3cb93691e`.

La documentation exige normalement Node.js 22+ et npm. Un export complet
généré au préalable peut être fourni avec
`-DCYDAW_PREBUILT_DOCUMENTATION=/chemin/Documentation` ; son intégrité est
validée avant son installation dans le runtime.

Le contournement GCC de CyAudioCore 8716ce6 est limité au build :
`cmake/CyAudioCoreLinux.cmake` produit une unité MIDI équivalente avec les types
de messages hors de la structure incomplète. Il ne modifie pas le checkout
partagé et conserve les contraintes de la file sans verrouillage.

## Deux installeurs distincts

- Windows : `.cyinstaller/cyinstaller.json`, `tools/release_cyinstaller.py`, setup `.exe`.
- Linux : `.cyinstaller/cyinstaller.linux.json`, `tools/release_cyinstaller_linux.py`, setup `.run`.

Les deux conservent `mrmybal.cydaw` et la même clé publique. Le script Linux
s'exécute sur Linux avec une CLI CyInstaller de confiance et son interface
correspondante. La clé privée reste hors du dépôt.

```sh
python3 tools/release_cyinstaller_linux.py \
  --engine /chemin/moteur/cyinstall --engine-source /chemin/sources/CyInstaller \
  --build-dir build/linux/CyDAW2_artefacts/Release \
  --output dist/cyinstaller/linux/v0.79.1 --key /chemin/prive/publisher.key
chmod +x dist/cyinstaller/linux/v0.79.1/*-setup.run
```

Le scope Linux initial est utilisateur. Le moteur installe dans
`~/.local/opt/CyDaw` par défaut et possède le dossier `_cyinstall`.
Configuration, données et documents restent hors du payload. Le lancement,
la confirmation du bon démarrage et la fenêtre de mise à jour utilisent le
même adaptateur que Windows, avec des processus POSIX sous Linux.

Ne pas déclencher de workflow ni publier automatiquement. Les setups en ligne
ne pourront être validés qu'après publication des releases signées. Une
validation sous Ubuntu ne couvre pas d'autres ABI FFmpeg, les périphériques
audio/MIDI physiques, les greffons Windows via Wine, ni les pilotes GPU réels.
