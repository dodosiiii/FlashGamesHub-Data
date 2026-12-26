# Flash Games Hub & Flash3DS

Écosystème homebrew C++ pour **Nintendo 3DS** et **New 3DS** réunissant :

- **Flash Games Hub** : l'application boutique / bibliothèque (`.3dsx` et `.cia`) permettant de parcourir, télécharger, vérifier, installer, mettre à jour et lancer les jeux Flash portés sur 3DS.
- **Flash3DS** (`flash3ds/`) : le moteur runtime 2D maison (Windows + 3DS) exécutant les jeux SWF convertis hors ligne — avec support **AVM1 (ActionScript 1/2)** et un nouveau moteur **AVM2 (ActionScript 3)** en cours de développement.

---

## Structure du dépôt

| Dossier / Fichier | Rôle |
|---|---|
| `source/`, `include/` | Code source C++ du Hub Nintendo 3DS (interface, réseau HTTPS, vérification de signatures, bibliothèque, sauvegardes, réglages). |
| `flash3ds/` | Moteur runtime 2D (`runtime/`), convertisseur SWF (`tools/swf2f3d.py`), analyseur/exportateur AS3/AVM2 (`tools/abc_inspect.py`), profils de jeux (`games/`) et tests (`tests/`). |
| `catalog.json` / `catalog.json.sig` | Catalogue canonique des jeux (schéma v1, version 30 — 69 entrées dont 10 disponibles) et sa signature détachée. |
| `data/` | Clone local du dépôt public [FlashGamesHub-Data](https://github.com/dodosiiii/FlashGamesHub-Data). |
| `romfs/` | Ressources embarquées dans le `.3dsx` (catalogue, manifeste, certificats, clé publique, polices, jaquettes). |
| `keys/` | Clé publique ECDSA P-256 (`manifest-signing-public.pem`) utilisée pour vérifier `catalog.json` et `hub.json`. |
| `game swf/` | Fichiers SWF sources locaux (10 AS1/AS2 et 3 AS3). |
| `github-upload/`, `game-release-upload/` | Paquets `.3dsx` / `.cia` préparés pour les Releases GitHub. |
| `tests/` | Tests unitaires du catalogue, des sauvegardes et des signatures de manifestes. |
| `build.ps1` | Script PowerShell de compilation du Hub (`FlashGamesHub.3dsx` et `FlashGamesHub.cia`). |

---

## Flash Games Hub (Nintendo 3DS)

### Fonctionnalités principales

- **Boutique en ligne & cache hors ligne** : téléchargement HTTPS depuis [FlashGamesHub-Data](https://github.com/dodosiiii/FlashGamesHub-Data) (`catalog.json` et `hub.json`), avec débit mesuré et estimation du temps restant.
- **Sécurité & intégrité** : vérification des signatures détachées **ECDSA P-256 / SHA-256** (`catalog.json.sig`, `hub.json.sig`), ainsi que de la taille et du SHA-256 de chaque paquet `.3dsx` / `.cia`.
- **Bibliothèque & sauvegardes** : suivi via `sdmc:/3ds/FlashGamesHub/installed.json` (schéma v3), raccourci tactile vers le dernier jeu lancé, mises à jour atomiques (conservation de l'ancienne version en cas d'échec), et archivage optionnel des sauvegardes `.3dsx` sous `sdmc:/3ds/FlashGamesHub/saves/`.
- **Double format** :
  - `.3dsx` : lancé via le service `hb:ldr` de Rosalina.
  - `.cia` : installé et lancé depuis le menu HOME (nécessite un environnement autorisant le gestionnaire de titres).
- **Accessibilité & langues** : interface et descriptions en français et anglais (détection de la langue de la console au premier lancement), contraste élevé et texte agrandi.
- **Contrôle de compatibilité** : blocage automatique du téléchargement/lancement si le catalogue ne déclare pas le modèle de console utilisé (Old 3DS / New 3DS) comme `supported`.

### Contrôles du Hub

- **Boutique (liste)** : `A` / tactile = ouvrir la fiche · `X` = rechercher · `Y` = filtrer par genre · `Select` = favoris.
- **Fiche jeu** : `B` = retour · `Y` = basculer `.3dsx` / `.cia` · `X` = ajouter à la file de téléchargement.
- **Bibliothèque** : `A` = lancer · `X` = mettre à jour · `Y` = favori · `B` = désinstaller.

### Mises à jour du Hub

La version courante est définie par `HUB_VERSION` dans le `Makefile` (`0.5.1` par défaut, surchargeable via `.\build.ps1 HUB_VERSION=0.5.1`). La clé privée de signature ne doit **jamais** être commitée : elle est fournie à GitHub Actions via le secret `HUB_SIGNING_KEY`.

---

## Moteur Flash3DS (`flash3ds/`)

Flash3DS partage un même cœur C++ et des formats binaires compacts entre le lecteur Windows (test/debug) et la Nintendo 3DS (`citro2d` / `citro3d` / `libctru`).

### 1. Moteur AVM1 (ActionScript 1 / 2)
- Convertisseur hors ligne [`flash3ds/tools/swf2f3d.py`](flash3ds/tools/swf2f3d.py) générant `timeline.bin` (format `F3DT`), les textures (`.t3x` sur 3DS), les polices filtrées (`.bcfnt`) et l'audio.
- Runtime C++ ([`runtime.cpp`](flash3ds/runtime/src/runtime.cpp)) gérant l'affichage 2D, les MovieClips, les boutons, les événements, les polices dynamiques, la sauvegarde (`SharedObject`) et le rapport de compatibilité `f3d_compat_report()`.
- Modes de pointeur configurables par jeu : tactile (`touch`), Circle Pad (`stick`) ou croix directionnelle (`dpad`).
- Interface graphique hors ligne : `flash3ds/Lancer le compilateur.bat` (`python tools/compile_gui.py`).

### 2. Moteur AVM2 (ActionScript 3 — expérimental)
Ajouté dans `flash3ds/runtime/src/` pour prendre en charge les jeux AS3 (`DoABC` + `SymbolClass` + `DefineBinaryData`) :

- [`tools/abc_inspect.py`](flash3ds/tools/abc_inspect.py) : parseur ABC v46.16, analyse d'opcodes et exportateur du conteneur binaire `F3D2` (`avm2.bin`).
- [`swf2f3d.py`](flash3ds/tools/swf2f3d.py) : exporte automatiquement `avm2.bin` lorsque des tags `DoABC` (72 / 82) sont détectés.
- [`avm2_abc.hpp`](flash3ds/runtime/src/avm2_abc.hpp) / [`avm2_abc.cpp`](flash3ds/runtime/src/avm2_abc.cpp) : parseur ABC v46.16 et chargeur `F3D2` en C++.
- [`avm2_vm.hpp`](flash3ds/runtime/src/avm2_vm.hpp) / [`avm2_vm.cpp`](flash3ds/runtime/src/avm2_vm.cpp) : interpréteur de bytecode (pile, locaux, scope chain, traits/héritage, `try/catch`, limite anti-boucle infinie, rapport `compat_report()`).
- [`avm2_builtins.cpp`](flash3ds/runtime/src/avm2_builtins.cpp) : types de base AS3 (`Object`, `String`, `Array`, `Vector`, `Math`, `trace`, `getTimer`…) et API `flash.display`, `flash.events`, `flash.geom`, `flash.text`, `flash.media`, `flash.utils`, `flash.ui`, `flash.filters`, plus stubs hors ligne (`ExternalInterface`, `URLLoader`, `SharedObject`, `Security`, `Capabilities`, `fl.transitions`).
- [`tests/avm2_test.cpp`](flash3ds/tests/avm2_test.cpp) : tests unitaires et smoke-tests sur les 3 SWF AS3 de `game swf/`.

**État vérifié sur les 3 SWF AS3 locaux** : les 3 fichiers se parsent intégralement (`consumed_all=True`, 0 opcode inconnu), exécutent leurs scripts d'init et instancient leur classe racine (`Preloader`, `GamePreloader`, `com.midasplayer.MainLoader`). **Reste à faire pour les rendre visuellement jouables** : résolution paresseuse des classes Box2D croisées, `MovieClip.addFrameScript`, et branchement de l'arbre `DisplayObject` AVM2 sur le renderer 2D/3DS.

---

## Jeux portés & catalogue

Le catalogue (`catalog.json` v30, mis à jour le `2026-12-25`) référence **69 jeux** : **10 disponibles** (tous vérifiés **Old 3DS** + **New 3DS**, en `.3dsx` et `.cia`) et **59 à venir** (`coming_soon`).

### Jeux disponibles dans le catalogue

| Jeu | ID | Version | Formats | Old 3DS / New 3DS |
|---|---|---|---|---|
| **The World's Hardest Game (1–4)** | `worlds-hardest-game-1` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Super Smash Flash** | `super-smash-flash` | `0.2.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Anodyne** | `anodyne` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Snailiad** | `snailiad` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Canabalt** | `canabalt` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Robot Wants Kitty** | `robot-wants-kitty` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Kingdom** | `kingdom` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Fear Less!** | `fear-less` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **Level Up!** | `level-up` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |
| **The Blocks Cometh** | `the-blocks-cometh` | `1.0.0` | `.3dsx` + `.cia` | ✅ / ✅ |

### Projets de portage Flash3DS locaux

Dans [`flash3ds/games/`](flash3ds/games/) se trouvent également les profils de portage/tests Flash3DS : `2`, `3-1`, `3-2`, `4`, `6`, `7`, `8`, `9`, `10`, `age-of-war`, `duck-life`.

### SWF locaux (`game swf/`)

- **AS1 / AS2 (10 fichiers)** : `2.swf`, `3 (1).swf`, `3 (2).swf`, `3 (3).swf`, `3 (4).swf`, `4.swf`, `6.swf`, `7.swf`, `8.swf`, `9.swf`.
- **AS3 / AVM2 (3 fichiers)** : `1.swf` (`GamePreloader`), `5 (1).swf` (`Preloader`), `5 (2).swf` (`com.midasplayer.MainLoader`).

---

## Compilation & installation

### Prérequis

- **devkitPro / devkitARM**, `libctru`, `citro2d`, `citro3d` dans `C:\devkitPro` (builds 3DS).
- **Python 3** + `Pillow` (et `ffmpeg` sur le `PATH` pour l'audio/vidéo SWF).
- **Visual Studio Build Tools (C++)** pour le lecteur Windows et les tests runtime.

### Compiler le Hub (à la racine)

```powershell
.\build.ps1        # Produit FlashGamesHub.3dsx et FlashGamesHub.cia
.\build.ps1 clean  # Nettoie les artefacts de build
```

- **Installation `.cia`** : copier `FlashGamesHub.cia` sur la carte SD et l'installer avec un gestionnaire CIA compatible.
- **Installation `.3dsx`** : copier `FlashGamesHub.3dsx` dans `/3ds/FlashGamesHub/` (catalogue et certificats déjà embarqués).

### Compiler / tester un jeu Flash3DS

```sh
cd flash3ds
make test
make new-game GAME=mon-jeu
make convert GAME=mon-jeu SWF="../game swf/2.swf"
make host GAME=mon-jeu   # Test sur Windows
make 3dsx GAME=mon-jeu   # Export .3dsx
make cia GAME=mon-jeu    # Export .cia
```

### Publier un jeu dans le catalogue

Lancer l'assistant graphique :

```powershell
python flash3ds/tools/publish_game_gui.py
```

Il met à jour les catalogues locaux et prépare les paquets dans `game-release-upload/` pour la Release permanente taguée `games` (voir [data/README.md](data/README.md)).
