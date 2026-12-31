# État AVM1 (ActionScript 1/2) et AVM2 (ActionScript 3)

## Périmètre

ActionScript 1 et 2 utilisent AVM1 (un seul interpréteur dans `runtime/src/runtime.cpp`).
ActionScript 3 utilise AVM2 (`runtime/src/avm2_abc.cpp`, `runtime/src/avm2_vm.cpp`,
`runtime/src/avm2_builtins.cpp`), exporté en `avm2.bin` par `tools/swf2f3d.py`
lorsque le SWF contient des tags `DoABC`/`DoABC2`, et chargé directement par `runtime.cpp`.

## Couverture actuelle

### AVM1 (AS1/AS2)
- 101 handlers `case 0xXX:` dans `runtime.cpp`, couvrant les 81 opcodes uniques
  détectés sur les 13 SWF AVM1 du dossier `game swf`.
- Fonctions, variables locales, arguments, retours, fermeture lexicale bornée,
  constructeurs utilisateur, héritage de prototypes, `With`, `eval`, `call`/`apply`.
- Contrôle de lecture des clips, événements courants, clips dynamiques, sons,
  champs texte et sauvegarde locale (`SharedObject`).
- Limites connues : `InvalidBranchTarget` sur `9.swf` (154) et `14.swf` (4, 1 script sauté),
  sémantique/coercitions AS1/AS2 encore partielles, API réseau/navigateur indisponibles.

### AVM2 (AS3)
- VM complète avec 148 handlers d'opcodes ABC et ramasse-miettes cyclique (GC).
- `avm2_builtins.cpp` couvre les 11 packages `flash.*` principaux des 8 SWF AS3
  (`display`, `events`, `external`, `geom`, `media`, `net`, `text`, `ui`, `utils`,
  `filters`, `system`) ainsi que `flash.errors`, `flash.accessibility`, `flash.xml`
  et `flash.printing`.
- `flash.display.Graphics` gère `moveTo`, `lineTo`, `curveTo` (subdivision Bézier),
  `drawPath`, `copyFrom`, `beginBitmapFill`, `drawRect`, `drawRoundRect`, `drawCircle`,
  `drawEllipse`, avec rendu des segments de ligne en quadrilatères orientés avec épaisseur.
- `flash.filters` expose désormais les propriétés et `clone()` de `GlowFilter`,
  `DropShadowFilter`, `BlurFilter`, `ColorMatrixFilter`, `BevelFilter`, `ConvolutionFilter`,
  ainsi que `GradientGlowFilter`, `GradientBevelFilter`, `DisplacementMapFilter`.
- `SharedObject.getLocal`/`flush`, événements souris/clavier/timers/enterFrame branchés
  sur le runtime hôte et la 3DS.
- Limites connues : `Loader.loadBytes` redirige les octets SWF fournis explicitement si le paquet local
  correspondant existe ; `Loader.load` distant ne choisit un SWF embarqué que si le
  convertisseur a identifié des symboles de niveaux de jeu ; `URLLoader`, `ExternalInterface`,
  `Font.registerFont` restent hors-ligne ; les filtres live ne sont pas
  composités dynamiquement ; `avm2.bin` doit être regénéré sur tous les SWF AS3.

## Validation exécutée

- `runtime_core_test` : **PASS**
- `avm2_test` : **PASS** (GC cyclique : 23 objets libérés ; chargement/exécution réelle de `games/1`, `games/5-1`, `games/5-2`)
- `build_host.ps1 -Game 10 -BuildOnly` : vérifié avec MSVC `/W4`

## Limite de conversion symboles

La limite `MAX_SYMBOL_DATA_BYTES` dans `tools/swf2f3d.py` a été portée à **32 MiB**
(alignée sur `kMaxAVM1ObjectBytes` dans `runtime.cpp`), ce qui lève l'ancien blocage
8 MiB rencontré par `1 (3).swf` et `15.swf` lors de l'audit précédent.

## Audit des SWF locaux

Le dossier `../game swf` contient 22 fichiers : 9 utilisent AVM2/AS3 et 13 AVM1.
Le relevé des octets AVM2 employés ne trouve pas d'opcode sans handler dans
`avm2_vm.cpp`. Cela ne suffit pas à valider un jeu : les blocages observés sont
dans les API Flash, les objets d'affichage attendus et les ressources chargées.

Le smoke-test AVM2 couvre maintenant automatiquement tous les `avm2.bin` présents
sous `games/*/romfs/` (six paquets actuellement). Les sorties actuelles montrent :

- `1` et `11` appellent `Loader.load`; leur ressource distante reste indisponible.
  Le SWF intégré de `1` est reconnu comme contenu de jeu grâce à ses symboles
  `GameLevel…` ; les bibliothèques API embarquées ne servent pas de fallback.
- `16` appelle `Loader.load`; `MochiServices` est ignoré hors ligne et ses enfants
  nommés sont créés avant le constructeur AS3. Sa ressource distante reste absente.
- `5-2` appelle `URLLoader.load` et tente une navigation HTTP vers
  `mygame.com`; le contenu distant n'est pas disponible dans le runtime hors ligne.
- `5-1` signale des appels `addEventListener` sur des objets nuls.
- `1 (1).swf` contient un SWF imbriqué de 1,3 Mo. Le convertisseur génère un paquet
  local séparé ; son marqueur de contenu autorise le préchargeur à le lancer hors ligne.

Ces cas expliquent certains écrans de chargement figés. Les tests tête seule
confirment que les jeux 1 et 16 conservent leur timeline principale après un échec
réseau ; ils ne prouvent pas encore que chaque jeu est jouable sur 3DS. Les jeux dépendant d'un serveur
doivent recevoir une ressource locale ou un remplacement compatible.

Le runtime sauvegarde aussi `compat-report-live.sav` après l'initialisation et
toutes les 120 frames, pour conserver les écarts déjà détectés si le jeu est
fermé de force. Sur 3DS, le rapport est dans
`sdmc:/3ds/flash3ds/<game-id>/compat-report-live.sav`.
