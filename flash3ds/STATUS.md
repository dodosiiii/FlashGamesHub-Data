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
- Limites connues : `Loader.load`/`loadBytes`, `URLLoader`, `ExternalInterface`,
  `Font.registerFont` restent des stubs hors-ligne ; les filtres live ne sont pas
  composités dynamiquement ; `avm2.bin` doit être regénéré sur tous les SWF AS3.

## Validation exécutée

- `runtime_core_test` : **PASS**
- `avm2_test` : **PASS** (GC cyclique : 23 objets libérés ; chargement/exécution réelle de `games/1`, `games/5-1`, `games/5-2`)
- `build_host.ps1 -Game 10 -BuildOnly` : vérifié avec MSVC `/W4`

## Limite de conversion symboles

La limite `MAX_SYMBOL_DATA_BYTES` dans `tools/swf2f3d.py` a été portée à **32 MiB**
(alignée sur `kMaxAVM1ObjectBytes` dans `runtime.cpp`), ce qui lève l'ancien blocage
8 MiB rencontré par `1 (3).swf` et `15.swf` lors de l'audit précédent.
