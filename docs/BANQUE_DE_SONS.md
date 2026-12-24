# La banque de sons et la recherche sémantique

La bibliothèque (F9, ou le Navigateur à droite du studio), à « Sons », montre tous les sons de la bibliothèque :
ceux des dossiers ajoutés par l'utilisateur et ceux des banques de CyDAW (téléchargées ou générées,
Options › Banques de sons). Il les range par catégorie, par instrument et par provenance.

La recherche se fait par nom, par catégorie et par banque. Avec un modèle CLAP installé, elle se fait
aussi **par description** (« kick sombre et percutant », « nappe aérienne », « vinyl crackle ») et
**par ressemblance** (« Sons similaires »). Cette recherche-là est **optionnelle** : sans modèle,
tout le reste fonctionne, et rien n'est téléchargé sans confirmation de l'utilisateur.

L'intégration reprend celle de CyTools AudioLibrary : modèle CLAP via transformers, vecteurs normés
en float16, recherche exacte par produit scalaire, catégories en zero-shot, licences affichées avant
tout téléchargement, révisions épinglées et SHA-256 vérifiés.

## La bibliothèque

- **Sources** : les dossiers de l'utilisateur (« Ajouter un dossier… », en bas de l'arbre) et les banques
  présentes sur le disque. « Montrer aussi les sons des banques » (menu ⋯ de la liste) les retire ou les
  remet.
- **Analyse** : chaque fichier est lu une fois, en tâche de fond, par un pool de fils. Elle mesure la
  durée, le niveau, la forme d'onde, le tempo et la tonalité. Un fichier qui n'a pas changé (même
  taille, même date) n'est pas relu.
  - Les notes d'un instrument ne passent pas par la détection de tempo ni de tonalité : leur nom
    les dit déjà, et la carte du sampler les joue.
  - Mesure sur les banques de l'auteur : 51 872 sons (27 Go) en une minute la première fois, et
    quelques secondes ensuite.
- **Cache** : `<cache>/samples/sample-library.bin` (Options › Emplacements › Cache), lu et écrit
  hors du fil de l'interface. L'ancien `sample-library.json` est relu une fois, puis remplacé.
- Un scan interrompu (fermeture de CyDAW) n'oublie aucun son : seul un scan allé au bout dit ce qui a
  disparu.

## Les catégories

Une catégorie appartient à une famille :

| Famille | Catégories |
| --- | --- |
| Batterie et percussions | kick, snare, clap, hat, cymbal, tom, perc, drums (boucles et kits) |
| Instruments | keys, guitar, bass, strings, brass, woodwinds, mallets (percussions mélodiques), folk (traditionnels), vocal |
| Synthés | synth, lead, pad, pluck |
| Effets sonores | fx |
| Autres | other, et les sons sans catégorie |

La catégorie d'un son vient de ces sources, de la plus forte à la plus faible :

1. **L'utilisateur** : « Changer » dans le volet, ou clic droit › Catégorie. Rien ne la change ensuite.
2. **Le catalogue des instruments d'usine** : le fichier qu'un instrument joue prend la catégorie
   de cet instrument, son nom (« Flûte à bec alto ») et la marque « note ». Pour une batterie, le nom
   du fichier dit la pièce : kick, caisse claire…
3. **Le nom du fichier, puis ses dossiers**, du plus proche au plus lointain. Les règles reconnaissent
   l'anglais et le français, par exemple « kick », « grosse caisse », « sn_ », « ltom », « violon »,
   « contrebasse ». Les mots de trois lettres ou moins ne comptent que comme mots entiers : « tom »
   est trouvé dans « FloorTom », mais pas dans « atomic » ; « arp » n'est pas trouvé dans « harp ».
4. **La banque entière**, en repli :
   - les instruments qui la jouent : la catégorie de la majorité de ses fichiers ;
   - une batterie : la pièce que son nom dit, sinon « percussions » ;
   - une banque qu'aucun instrument ne joue : son titre, puis sa description du registre
     (Frankensnare → caisses claires, contrebasse de D. Smolken → basses).
5. **CLAP** (optionnel) : un son que rien de ce qui précède ne classe reçoit la catégorie la plus
   proche, si le modèle en est assez sûr (probabilité ≥ 0,4 sur l'ensemble des catégories). La
   colonne Cat. l'affiche alors en couleur d'accent.

Quand les règles des noms changent, leur version change aussi
(`sampleCategoryRules`, aujourd'hui 7), et le scan suivant recalcule les catégories venues des noms
et des banques, sans relire l'audio.

Sur les banques de l'auteur, il reste 228 sons sans catégorie sur 51 872 avant CLAP : sons
expérimentaux et « Misc » de VSCO.

## La bibliothèque : une seule, sous trois formes

Tout ce qui se parcourt est au même endroit, avec les mêmes gestes : sons, instruments, préréglages,
effets, modèles de sons, projets modèles et banques.

- **La grande fenêtre** : Affichage › Bibliothèque, **F9**, ou ⤢ dans le Navigateur. ⤢ lui donne toute la
  fenêtre du studio, ⧉ la sort dans une vraie fenêtre Windows. Échap la ferme.
- **Le Navigateur**, à droite du studio : la même bibliothèque en étroit. Les deux partagent l'endroit
  montré, la recherche et l'élément choisi. Le bouton de l'endroit ouvre l'arbre, l'entonnoir les filtres.
- **La petite liste** ouverte par un +, un pad, une couche, la branche d'un conteneur, un slot du lanceur
  ou « Piste instrument avec… » : seulement ce qui peut aller là, en arbre, avec une recherche.

### L'arbre, la liste, le volet

- **L'arbre** : Favoris, Récents, Tout ; puis chaque sorte avec ses catégories et leurs nombres ; puis, sous
  « Sur le disque », les banques et mes dossiers. Les sons ont deux niveaux de catégories (famille, puis
  catégorie). Les « Briques techniques » (les nœuds) ont leur branche dans Effets.
- **La recherche** porte sur l'endroit montré, sans accents ni casse. Depuis Tout, elle cherche dans toutes
  les sortes et groupe les réponses (« tout voir » ouvre un groupe) ; pour les sons, ceux dont le nom porte
  les mots passent d'abord. « Par le sens » (l'ampoule du Navigateur) cherche les sons par description.
- **Les filtres** sont des boutons au-dessus de la liste, plusieurs valeurs à la fois : origine, instrument,
  type, tonalité, tempo et durée pour les sons ; origine et appareil ailleurs. Le nombre à côté d'une valeur
  dit combien elle en donnerait. « Installés seulement » cache ce qui reste à télécharger. Quand rien ne
  correspond, un bouton efface la recherche et les filtres.
- **La liste** se trie par ses en-têtes. Un élément absent du disque montre la taille à télécharger.
- **Le volet** : aperçu, « Écouter », catégorie, origine, auteur, licence, état, fichier, et le bouton qui
  charge, avec ce qu'il fera écrit dessus (« Remplacer l'instrument de « Basse » »). La catégorie d'un son
  s'y change.

### Les gestes

| Geste | Effet |
| --- | --- |
| Clic, flèches | Choisit et fait entendre (« Écouter en cliquant », en bas, l'arrête) |
| Double-clic, Entrée | Charge là où la ligne du bas le dit |
| Glisser | Sur une piste, ses périphériques, une branche, un slot du lanceur, un pad, ou dans le vide |
| Clic droit | Toutes les actions possibles |
| Étoile | Favori, pour toutes les sortes |

Un instrument chargé sur une piste instrument prend la place du sien : les effets et les clips restent
(« Sur une nouvelle piste » est le deuxième bouton).

### Écouter avant de charger

Rien n'est ajouté au projet : l'écoute a son propre graphe, à côté de la lecture (`LibraryAudition.*`), et
ne change ni l'historique d'annulation ni le transport.

- **Un son** : tel quel, ou **au tempo du projet** (case en bas, cochée par défaut) pour une boucle dont le
  tempo est sûr (dans son nom, saisi à la main, ou bien détecté sur une boucle qui n'est pas une note tenue).
  Elle est étirée sans changer de hauteur, sur un nombre entier de temps, et rejouée en boucle ; quand le
  transport tourne, elle entre sur le temps où il en est (après la latence du mix) et s'y recale s'il saute.
  Une boucle au tempo incertain, ou de plus de 32 s, s'écoute telle quelle.
- **Un instrument, un préréglage, un modèle de son** : une phrase, une note ou un accord.
- **Un effet, le préréglage d'un effet** : sur un son d'essai (batterie, accords) ou sur le dernier son
  écouté.
- **Pas d'écoute** pour les plug-ins VST3, les projets modèles, les banques, les assemblages d'instruments,
  les conteneurs vides, les modulateurs, les briques techniques et ce qui n'est pas encore téléchargé : le
  volet dit pourquoi.

### Les préréglages d'une carte

Le bouton de liste d'une carte ouvre les siens : recherche, catégories, favoris. Un clic en essaie un sur la
piste ; Échap (ou « Revenir à … ») remet les réglages d'avant ; « Enregistrer sous… » garde les siens ;
« Voir dans la bibliothèque » les montre en grand.

### Les banques

« Banques de sons », dans l'arbre ou par Options › Banques de sons…, liste chaque banque : auteur, licence,
provenance, taille, état. Le volet la télécharge, la génère ou la supprime (à la corbeille) ; la barre du bas
montre l'avancement et l'arrête. Rien ne se télécharge sans un clic.

### La vitesse

Deux catalogues, chacun lu et construit hors du fil de l'interface : `SampleCatalog` pour les sons,
`LibraryCatalog` pour le reste (environ 2 400 éléments, 1 960 fichiers de préréglages compris). Une requête
est une seule passe sur des textes réduits d'avance ; les listes ne dessinent que les lignes visibles.
Mesures sur la machine de l'auteur, 51 915 sons et 2 421 autres éléments : une requête de 0,1 à 10 ms, la
recherche dans toute la bibliothèque 40 ms, et des images de 1 à 3 ms en passant d'un endroit à l'autre
(une image isolée a atteint 43 ms quand d'autres programmes occupaient le processeur).

### Dans le code

`LibraryTaxonomy.*` (sortes et catégories), `LibraryCatalog.*` (le catalogue, les favoris, les récents),
`PluginScan.*` (les VST3 et CLAP trouvés), `LibraryAudition.*` (l'écoute), `LibraryActions.*` (où et comment
charger), `InstrumentSwap.*` (un instrument à la place d'un autre, d'une seule carte ou à voix), `LibraryView.*` (l'arbre, la liste, le volet), `LibraryPicker.cpp` (la petite liste),
`LibraryWindow.*` (la grande fenêtre et la commande `library_window`), `BrowserView.*` (le Navigateur).

## La recherche sémantique (optionnelle)

### Comment elle marche

1. Un **modèle CLAP** place les sons et les phrases dans un même espace de 512 dimensions.
2. Chaque son de la bibliothèque y reçoit un vecteur : c'est **l'index**. Un son long est écouté par
   quatre fenêtres de 10 s au plus, dont on fait la moyenne.
3. Une phrase reçoit aussi un vecteur : la moyenne du vecteur de la phrase seule et de celui de
   « the sound of … ». Les sons les plus proches (produit scalaire exact, quelques millisecondes pour
   50 000 sons) sont la réponse.
   - Parmi trois fois plus de candidats que montrés, un son remonte un peu (+0,08 au plus) quand les
     mots de la phrase sont dans son nom, sa catégorie, son instrument ou sa banque. Le modèle
     entend, les noms disent : « tuba » met ainsi le tuba de War Tuba près du haut.
   - Les sons sont notés de 0 à 100 sur la plage habituelle du modèle avec une phrase (similarité de
     0,2 à 0,7, mesurée sur 51 872 sons) et passent par les mêmes filtres que l'arbre.
4. Le modèle ne lit que l'anglais. Les mots français courants du son sont donc traduits d'abord
   (« grosse caisse sombre » → « kick drum dark »), et le navigateur affiche ce qui a été cherché.
5. **Sons similaires** : le vecteur d'un son trouve les sons les plus proches, sans lui-même.

### La fenêtre (Options › Recherche sémantique des sons)

Elle procède en trois étapes.

**1. Le moteur.** C'est le Python qui fait tourner le modèle : par défaut celui du compagnon (son
environnement), ou un autre qu'on indique.
- « Vérifier » dit ce qu'il a : PyTorch, transformers, carte graphique ou processeur.
- « Installer le moteur (processeur | carte NVIDIA) » fabrique l'environnement du compagnon :
  `setup --torch cpu|cuda --clap` installe numpy, PyTorch, puis `transformers==4.57.6`.
- Une confirmation montre d'abord la destination, la provenance (PyPI, download.pytorch.org), la
  taille (environ 200 Mo pour le processeur, 2,5 à 3 Go pour NVIDIA) et les licences : PyTorch
  BSD-3-Clause, transformers Apache-2.0, numpy BSD-3-Clause.

**2. Le modèle.** Chaque modèle du catalogue (`Factory/models.json`) a une fiche :
- ce qu'il fait ;
- sa **licence**, avec « Lire la licence » et « Page officielle », et la note qui l'accompagne ;
- sa provenance (hôte, révision épinglée) et sa taille.

« Télécharger (…) » demande une confirmation : nom, source, taille, nombre de fichiers vérifiés,
dossier, licence. Si la licence demande à être acceptée, la case « J'ai lu cette licence et je
l'accepte personnellement » doit être cochée. Elle n'est jamais pré-cochée ni retenue, et CyDAW
refuse l'installation sans elle.

« Depuis un dossier… » prend les fichiers d'un dossier qui les a déjà, par exemple ceux de CyTools
AudioLibrary. Chaque fichier est vérifié (taille et SHA-256) avant d'être copié.

Un modèle installé peut être « utilisé pour la recherche » ou « retiré » (il part à la corbeille).

| Modèle | Licence | Taille | État |
| --- | --- | --- | --- |
| LAION-CLAP (HTSAT), `laion/clap-htsat-unfused` @ `8fa0f1c6` | Apache-2.0 | 615 Mo | conseillé, essayé |
| LAION-CLAP Music (larger), `laion/larger_clap_music` @ `a0b4534a` | Apache-2.0 | 777 Mo | pas encore essayé avec CyDAW |

**3. L'index.**
- Il affiche le nombre de sons indexés et l'appareil (carte graphique ou processeur).
- « Indexer maintenant » lance l'indexation, « Arrêter » l'interrompt. Ce qui est déjà fait reste,
  enregistré tous les 1 000 sons.
- Les cases « Indexer les nouveaux sons automatiquement » et « Donner une catégorie aux sons sans
  nom parlant » activent l'indexation et les catégories automatiques. Elles restent inactives dans
  les sessions automatisées tant qu'on ne les demande pas.
- Un fichier changé est indexé à nouveau, un fichier disparu quitte l'index.
- Mesure sur une RTX 3090 : 75 à 100 sons par seconde, soit environ 10 minutes pour 51 872 sons,
  une seule fois.
- Le modèle est déchargé après 10 minutes sans usage, ce qui libère la mémoire de la carte.

### Licences

Les licences de CyDAW, du moteur et des modèles sont distinctes. La fenêtre rappelle qu'une
information manquante ne donne aucun droit et que la licence d'origine fait foi. Le reçu
(`receipt.json`) du modèle consigne :
- la provenance, la révision et la date ;
- le SHA-256 de chaque fichier ;
- la licence affichée, et si l'utilisateur l'a acceptée (`acceptedByPerson`).

Un agent (MCP) ne passe jamais `acceptLicence: true` de lui-même : il montre la licence et demande.

### Ce qui tourne où

- `tools/companion/cydaw_companion/clap_worker.py` :
  - `clap-worker --model DIR` lance le modèle. Il écoute **127.0.0.1 seulement**, sur un port à lui
    qu'il annonce (`{"port": N}`), et sert une seule connexion en lignes JSON : `info`,
    `embed_text`, `embed_audio`, `shutdown`. Il s'arrête quand la connexion se ferme.
  - Il ne télécharge rien (`HF_HUB_OFFLINE`). Le modèle est le dossier installé par CyDAW.
  - `clap-check` dit ce que le Python a.
- **Le décodage audio** est fait par CyDAW (JUCE : mono, 48 kHz, fenêtres de 10 s au plus). Il passe
  le son au worker dans des fichiers float32 du cache (`semantic/work`).
- **Les caractéristiques log-mel** sont calculées par torch, sur la carte graphique, pour tout un
  lot : répétition puis remplissage à 10 s, STFT centrée, Hann, filtres mel « slaney », dB. C'est
  vingt fois plus rapide que l'extracteur de transformers, qui travaille son par son en numpy. Au
  chargement, le worker vérifie qu'elles donnent les mêmes vecteurs que celles de transformers
  (similarité ≥ 0,995 ; mesuré : 1,000 avec transformers 4.57 et 5.15). Sinon il revient à
  l'extracteur de transformers.
- **Les vecteurs** sont dans `<cache>/samples/semantic/<modèle>_<version>.cyvec` : float16, avec
  par fichier son chemin, sa taille et sa date.
- **Les modèles** sont dans `<Modèles IA>/<id>/<version>/` (Options › Emplacements › Modèles IA,
  `%LOCALAPPDATA%/CyDAW/Models` par défaut).
- **Les téléchargements** :
  - Chaque fichier passe par `<téléchargements>/models/…/*.part` et reprend où il s'était arrêté
    (requête Range).
  - Il est vérifié (taille et SHA-256 calculé pendant le téléchargement) avant d'être déplacé.
  - Un fichier qui n'est pas celui attendu est refusé et effacé.
  - Le reçu est écrit en dernier : sans reçu, le modèle n'est pas installé.

## Pilotage (port de contrôle, MCP)

- `samples_status` donne, en plus de l'existant :
  - `loaded`, `includeBanks`, `banks` ;
  - `categoryCounts`, `familyCounts` et `sourceCounts` ;
  - `bankHints` : la catégorie et l'instrument de chaque banque entière.
- `sample_folders {includeBanks}` inclut ou retire les banques.
- `search_samples` :
  - filtres `family`, `source` (id de banque) et `instrument` ;
  - avec un modèle, `semantic: "…"` (français ou anglais, réponse `english`) ou `similar: chemin`,
    qui classent par `score` (0 à 100) et `similarity`.
- `ai_models` :
  - liste les modèles (licence, note, taille, provenance, installé, actif, reçu), les paquets du
    moteur et leurs licences, et l'installation en cours ;
  - actions : `install` (avec `acceptLicence` si la licence le demande, décision de l'utilisateur),
    `import` + `folder`, `cancel`, `remove`, `use`, `checkEngine`.
- `semantic_index` :
  - actions `start`, `stop`, `classify`, `autoIndex`, `autoCategories` ;
  - rend l'état (`indexed`/`total`, appareil, erreur) et celui du moteur.
- `browse_samples {query, semantic, family, category, source}` montre une recherche dans le
  Navigateur : par nom, ou par description quand `semantic` vaut true.
- `show_dialog {name: "semantic"}` ouvre la fenêtre de la recherche sémantique ;
  `show_dialog {name: "library"}` ouvre la bibliothèque.
- `library_window` :
  - l'endroit : `show`, `detached`, `maximised`, `place` (all, favourites, recent, sound, instrument,
    preset, effect, model, project, bank), `branch`, `sub` ; `tab` (samples, instruments, effects,
    presets) marche toujours ;
  - ce qu'on cherche : `query`, `semantic`, `installed`, `origins`, `devices`, et pour les sons
    `filters` (`{category: ["kick", "snare"], source: ["bank:vcsl"], type: […], key: […], tempo: […],
    length: […], group: […]}`), `sort` (name, category, group, source, type, length, bpm, key,
    channels, rate, score), `ascending` ;
  - l'élément : `select` (un des `ids`), `listen` (`phrase`, `material`), `favourite`, `load` (true : ce
    que dit `action` ; un nombre : un autre des `choices`) ;
  - `pick` (device, instrument, pad, track) ouvre la petite liste d'un + ;
  - rend les lignes, le total, les comptes de l'arbre (`tree`) et des filtres (`facets`), les premiers
    éléments (`names`, `ids`, `entries` : origine, licence, état), et les temps (requête, construction,
    image la plus lente).
- `library_perf {items}` mesure le catalogue sur autant de sons (construction et requêtes types).
- `preview_sample {path, start, atTempo}` : avec `atTempo`, une boucle au tempo sûr au tempo du projet
  (`loopBeats`, `fromBpm`, `tempo`) ; `preview_sample {query: true}` dit ce qui joue (`position` dans
  la boucle, `transportPosition`, `transportPlaying`, `latencySeconds`).
- `classify_samples` : avec un modèle installé, c'est CLAP de la recherche sémantique qui classe.
  Sinon, l'ancien script `tools/samples/classify_samples.py`.

## Test

`tests/v2_library_check.py` (ctest `cydaw2_library_check`, silencieux et hors ligne), avec ses propres
banques, dossier et emplacements : l'arbre et ses comptes, une branche, les filtres, « Installés
seulement », la recherche dans tout ; les favoris et les récents, gardés d'une session à l'autre ; l'écoute
d'un instrument, d'un effet et de leurs préréglages, le projet laissé intact et rien de téléchargé ; un
instrument à la place d'un autre, l'effet gardé ; la petite liste d'un +, tapée puis double-cliquée ; un
effet glissé du Navigateur sur les périphériques, après « Nouveau projet » ; les préréglages d'une carte,
essayés puis rendus par Échap ; aucune image retenue pendant la lecture.

`tests/v2_tempo_audition_check.py` (ctest `cydaw2_tempo_audition_check`, silencieux) : une boucle de
batterie de quatre temps nommée « 100bpm » et un coup, dans un dossier à lui ; la boucle écoutée à
120 BPM (quatre temps, 100 → 120), un coup tel quel, l'entrée sur le temps du transport et sans
dérive, le recalage après un saut de la tête de lecture, le changement de tempo suivi, la case
décochée. Le moteur : `stretchedLoopKeepsItsBeats` (`cydaw_engine_tests`) — la boucle étirée dure
exactement ses temps au nouveau tempo, ses clics y tombent, une note tenue garde sa hauteur.

`tests/v2_sample_search_check.py` (ctest `cydaw2_sample_search_check`) est silencieux et hors
ligne. Tout lui appartient : registre de banques, emplacements, réglages de la bibliothèque
(`CYDAW_SAMPLES_SETTINGS`), catalogue de modèles servi par un serveur local
(`CYDAW_MODELS_CATALOGUE`). Il vérifie :
- les catégories venues du catalogue, des noms et des dossiers ;
- l'exclusion et le retour des banques, les comptes, les filtres ;
- le refus d'un modèle sans sa licence acceptée, le reçu, le refus d'un fichier au mauvais SHA-256 ;
- avec un vrai CLAP (`CYDAW_TEST_CLAP_MODEL` et `CYDAW_TEST_CLAP_PYTHON` dans CMake) :
  - le modèle « téléchargé » depuis le serveur local, l'index ;
  - « kick drum » et « closed hi-hat » trouvent le bon son ;
  - le français est traduit ;
  - « Sons similaires » sur le kick ;
  - les catégories CLAP ne s'appliquent qu'aux sons que rien ne nommait.
