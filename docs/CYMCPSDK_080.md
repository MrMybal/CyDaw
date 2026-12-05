# Intégration CyMCPSDK 0.8.0

Le chat, le serveur MCP HTTP et `cydawctl gateway` exposent un ToolGateway
(cinq outils), ou un CodeModeGateway (six outils). Les fonctions métier gardent
leurs schémas, descriptions, politique d'accès et dispatch vers le thread UI.
La découverte ne transmet que des résumés ; `cy_tools_describe` charge le schéma
nécessaire. `cy_tools_search` accepte `view:"categories"`, les comptes,
`category`, `query` et les curseurs. Les préfixes sont décrits dans
[AssistantGuide.md](AssistantGuide.md). Les anciens noms restent acceptés par
`cydawctl call/describe` ; MCP et les scripts Code Mode utilisent les noms préfixés.

Compilation : `CYDAW_ENABLE_ASSISTANT=ON` conserve le chat et le MCP desktop.
`CYMCP_BUILD_CODE_MODE=ON` (par défaut) lie `CyMCP::CodeMode` et QuickJS-NG statique ;
`CYMCP_QUICKJS_SOURCE_DIR` permet une source locale hors réseau. Sans cette
option le gateway ordinaire fonctionne. Le SDK est figé au commit
`721df76c33e49d7d7b05bb55dc388e2b2207184b` (0.8.0 avec correction des délais HTTP
en parallèle). `CYDAW_CYMCPSDK_SOURCE_DIR` peut fournir un checkout local >=0.8.0.
Pour une archive de sources vérifiée sans son dépôt Git,
`CYDAW_CYMCPSDK_SOURCE_REVISION` indique son commit exact dans `cydawctl --version`.

Configuration de l'application et de la CLI par environnement :

| Variable | Défaut | Effet |
| --- | --- | --- |
| `CYDAW_MCP_CODE_MODE` | `1` si compilé | `0` choisit ToolGateway ; `1` expose `cy_tools_execute`, avec erreur explicite si le module est absent |
| `CYDAW_MCP_DOCUMENTATION` | `1` | Indexe à la demande le guide IA livré et le manuel CyDoc local ; `0` désactive cet index |
| `CYDAW_MCP_DOCUMENTATION_INDEX` | vide | Fichier JSON de configuration, prioritaire sur l'index standard |
| `CYDAW_TRACE_FILE` | vide | Capture opt-in, seulement avec `CYMCP_ENABLE_INSIGHT=ON` |

Les options s'appliquent aux nouvelles connexions. Les profils Free, Local
contrôlé, Jeton seul, Protégé, le jeton et le dossier autorisé conservent leur
fonctionnement. Chaque connexion possède son gateway et ses résultats privés.
Le même ResourceRegistry est fourni au gateway et au serveur MCP. Les quotas
SDK sont conservés : 64 MiB/128 résultats en mémoire et TTL de cinq minutes.
Aucun répertoire de spool ou outil FileSearch externe n'est activé.

La pagination d'un résultat exige un serveur actif (`--port`) : le processus CLI
hors ligne libère ses ressources à sa fermeture. `cydawctl list` hors ligne donne
les résumés sans schémas ; `describe` charge un seul schéma.
Le guide livré est `AssistantGuide.md`, à côté des exécutables. Le dossier
`Documentation/` reste l'export CyDoc géré avec son propre inventaire d'intégrité.

Exemple d'index (chemins relatifs au fichier JSON, sélectionnés par l'hôte) :

```json
{"enabled":true,"entries":[
  {"id":"ai","title":"CyDaw agent guide","uri":"cydaw://documentation/ai",
   "kind":"ai","format":"markdown","mime_type":"text/markdown",
   "language":"en","path":"AssistantGuide.md"},
  {"id":"manual","title":"Manuel CyDoc","kind":"app","format":"cydoc",
   "uri":"https://mrmybal.github.io/CyDaw/manual/Documentation.html#/fr/overview"}
]}
```

Une liste vide ou `enabled:false` désactive l'index. CyDoc, Markdown, HTML, PDF,
OpenAPI et les étiquettes personnalisées sont conservés sans interprétation ni
téléchargement. Seules les entrées avec `path` deviennent lisibles par MCP.
Leur corps est chargé à la première lecture (8 MiB par document, 64 MiB cumulés), puis conservé comme
instantané immuable. Les liens seuls affichent `readable:false`. Ne pas exposer
un bundle CyDoc HTML comme texte en espérant convertir ses pages : enregistrer
des exports textuels autorisés pour la lecture MCP hors ligne.

Exemples pour un serveur actif (les appels CLI utilisent le MCP natif) :

```powershell
cydawctl --port=47830 gateway cy_tools_search '{"view":"categories"}'
cydawctl --port=47830 gateway cy_tools_search '{"category":"tracks","query":"mixer"}'
cydawctl --port=47830 describe set_tempo
cydawctl --port=47830 call session_status
cydawctl --port=47830 gateway cy_tools_search '{"view":"documentation","kind":"ai"}'
cydawctl --port=47830 gateway cy_resources_read '{"uri":"cydaw://documentation/ai"}'
cydawctl --port=47830 gateway cy_tools_call '{"name":"catalog.list_factory_effects","arguments":{"limit":50},"grep":{"text":"name","limit":2,"context_lines":1}}'
```

Pour continuer le grep, appeler `cy_resources_grep` avec `uri:resource.uri`,
`cursor:nextCursor`, `text:"name"`, `limit:2`, `context_lines:1` et les mêmes
autres options. Le résultat complet reste dans le serveur ; ne pas rappeler
la commande. Grep natif littéral, sans `rg`, shell ni autre exécutable.

Code Mode (`CYDAW_MCP_CODE_MODE=1`) :

```js
const tracks = await tools.call('tracks.list_tracks', {limit: 10});
const effects = await tools.call('catalog.list_factory_effects', {limit: 2});
return {tracks: tracks.tracks.map(t => ({id:t.trackId,name:t.name})),
        effects: effects.effects.map(e => e.key)};
```

Passer ce corps dans `cy_tools_execute({code:...,input:{}})`. La réponse contient
`result` et `calls`. La VM appartient à CyDaw ; elle ne lance aucun processus.
Les handlers restent séquentiels, coopèrent à l'annulation et passent par les
politiques existantes. Un échec ne rejoue et n'annule aucune mutation terminée.

Codex App Server et les API compatibles outils acceptent le gateway dynamique.
Les CLI `codex-exec`, Claude Code et ACP utilisent leur configuration MCP native
pointant vers l'adresse `/mcp` de CyDaw, avec le jeton exigé par le profil.
Le chat actuel expose des connexions API ; aucune voie CLI dynamique non prise
en charge n'est ajoutée. La passerelle Python historique reste indépendante.

CyInsight : `CYMCP_ENABLE_INSIGHT=OFF` supprime toute dépendance runtime. En mode
ON, le SDK vérifie CyInsightLib >=0.1.1 en bibliothèque partagée, ou récupère
le commit figé `bc844721f2c1be0d037cc506be4f7d0d921329a4`. Une cible hôte ou
`FETCHCONTENT_SOURCE_DIR_CYINSIGHTLIB` peut fournir cette dépendance. Chaque
exécutable possède une session avant ses producteurs, détruite après leurs
workers. Les noms de traces sont statiques ; paramètres, scripts, liens et
résultats restent exclus. La DLL commune et les licences sont copiées sous Windows.

Tests portables, sans dépendance au bureau (mêmes sources d'intégration) :

```sh
cmake -S tests/assistant -B build/mcp-off -DCYMCP_BUILD_CODE_MODE=OFF
cmake --build build/mcp-off --config Release
ctest --test-dir build/mcp-off -C Release -j 8 --output-on-failure
cmake -S tests/assistant -B build/mcp-on -DCYMCP_BUILD_CODE_MODE=ON
cmake --build build/mcp-on --config Release
ctest --test-dir build/mcp-on -C Release -j 8 --output-on-failure
```

Ces cibles compilent Core et Code Mode sur Windows/Linux/Android sans transports
desktop. Pour Android : fournir le toolchain NDK 26+, ABI et API >=26, construire
les exécutables puis les lancer sur l'appareil. Cela ne porte pas le chat ni le
desktop CyDaw sur Android. Les tests desktop `cydaw2_assistant` vérifient en plus
le transport HTTP réel et les profils. Consulter le rapport de vérification local
pour les plateformes et configurations effectivement exécutées.

Le lanceur `python tests/run_assistant_android.py --build build/mcp-android
--serial IDENTIFIANT --jobs 4` déploie les exécutables de test dans son propre
répertoire temporaire Android et lance les suites en parallèle.
