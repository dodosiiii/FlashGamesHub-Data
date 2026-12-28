# Flash3DS

État consolidé d’AVM1 (ActionScript 1/2), couverture et limites :
[STATUS.md](STATUS.md).

Flash3DS v0.12 is a first, deliberately limited 2D runtime for exploring SWF
ports. It shares a small `timeline.bin` format between a Windows host player
and a Nintendo 3DS build.

## Build and test

Requirements:

- Python 3 and Pillow (`python -m pip install -r requirements.txt`) for bitmap
  decoding and texture resizing.
- FFmpeg on `PATH` to convert SWF MP3/Nellymoser audio and supported SWF video
  codecs to offline PCM/bitmap assets (optional for movies without these codecs).
- Visual Studio Build Tools with the C++ workload for the Windows host.
- devkitPro/devkitARM, libctru, citro2d and citro3d for the 3DS build.

From this directory:

```sh
make test
make new-game GAME=demo
make convert GAME=demo SWF="path/to/game.swf"
make analyze-controls GAME=demo SWF="path/to/game.swf"
make analyze-all-controls SWF_DIR="../game swf"
make host GAME=demo
make 3dsx GAME=demo
make cia GAME=demo
```

The checked-in `games/test-rectangle/` project is a generated smoke-test movie:
run `make host GAME=test-rectangle` to verify the desktop player. In stick mode,
use the arrow keys to move the cursor and `Z` to click; `X`, `C`, `V`, Enter and
Shift map to B, X, Y, Start and Select. Mouse input is also available.
The `10` profile uses D-pad mode so its crosshair pointer and editable name
field can be selected while the game stays visible on the top screen; on 3DS,
move with the D-pad and press A to click. The virtual keyboard opens after
selecting the name field.
`make test` also runs queued-message checks for all three Windows cursor modes
and headless one-frame input playback against the five checked-in game profiles.
The 3DSX build stages a runtime-only RomFS: it packages generated T3X textures
and BCFNT fonts, while leaving source PNG/JPG and TTF/OTF files out of the
launchable artifact. F3DT version 18 also omits flattened root-frame
rectangles when the interactive v14 sprite tree is present, avoiding a second
copy of visuals already used by the runtime. The 3DS backend adjusts texture
and text-cache limits for Old and New 3DS models.
The converter tests include a minimal-valid-operand acceptance subtest for each
of the 101 supported AVM1 opcodes and malformed-operand cases for all 19 long
actions; independent runtime and deeper operand-edge coverage remains incomplete.
The headless run writes and validates `build/tests/runtime/compat-summary.tsv`,
with unsupported API counts grouped by game profile. These tests do not replace
physical 3DS touch/stick/d-pad verification.

`make host` opens the Windows player window. Since SDL2 is not installed in
this workspace, the current host backend uses the Windows GDI API; the runtime
core and `timeline.bin` format are shared with the 3DS backend.

The template's icon and banner are replaceable PNG placeholders. Regenerate
them with `python tools/generate_placeholders.py`.
`make cia GAME=demo` also packages `build/demo/demo.cia` using the game's
`icon.png` and `banner.png`; banner audio is silent.

The converter also works directly:

```sh
python tools/swf2f3d.py "path/to/game.swf" games/demo/romfs
```

It writes `timeline.bin` and `conversion-report.json` into the game's ROMFS.
The report lists unsupported SWF tags, audio assets, and whether ActionScript
was detected.
To provide a SWF `DefineEditText` family that is not installed on the host,
place its `TTF` or `OTF` file in `games/<game>/romfs/fonts/`; the filename can
differ from the family name because Flash3DS reads the font's internal family
metadata. On Windows, the converter and host can also use matching installed
system families. Provide one source file per family:
`make 3dsx GAME=<game>` compiles bundled and extracted TTF/OTF fonts to
family-named BCFNT files for the 3DS export; Windows system fonts are not copied
automatically, so bundle the source font when the 3DS game needs it. If the
requested family is neither installed nor bundled, rendering falls back to
another available font.
On 3DS, editable text is enlarged toward a 9-pixel screen height when its
existing text field has room; wrapped text keeps its original sizing to preserve
line layout, and drawing remains clipped to the field.
The host can also load the shared, private font pack in `assets/fonts/` without
installing any fonts in Windows. Its alias table applies the substitutions
listed in the supplied pack notes, plus approximate replacements for Verdana,
Akbar, Apple Casual, and Santa Fe LET. These replacements are not the original
typefaces. The usable pack contains 90 font files across 34 families; Tinos is
left out because its supplied license file is empty. The converter records a
glyph whitelist from static and initial editable text plus common Latin
characters. The 3DS build exports only font families referenced in the
converted timeline and limits each BCFNT to that whitelist, keeping the ROMFS
smaller. Text created dynamically from data unavailable during conversion may
still need extra glyphs or fonts added to the game's `romfs/fonts/` directory.
For a direct converter invocation, pass the font directory explicitly:

```sh
python tools/swf2f3d.py "path/to/game.swf" games/demo/romfs --font-dir games/demo/romfs/fonts
```

### Interface graphique de compilation hors ligne

Sous Windows, lance `Lancer le compilateur.bat` ou exécute `python tools/compile_gui.py`.
L'interface permet de choisir le dossier Flash3DS, un SWF, l'identifiant du jeu et la
sortie voulue : données seules, build PC, 3DSX, CIA ou tout. Elle réutilise le
convertisseur SWF, l'analyseur de commandes et le script `package_offline.ps1` déjà
présents dans ce dépôt. Les conversions et builds restent locaux ; aucun service réseau
n'est utilisé. Le type SWF est analysé avant conversion : AVM2/ActionScript 3 est signalé
comme incompatible et la conversion est bloquée. Le journal affiche les comptes réels du
rapport, dont le ratio de frames converties ; ce ratio décrit le fichier choisi et ne
prétend pas mesurer la compatibilité globale de l'émulateur.

SWF video frames, when supported by the installed FFmpeg build, are decoded
during conversion and written as bitmap assets alongside the generated
`timeline.bin`.

`make convert` also scans SWF button tags, static text, keyboard scripts and
pointer events. It writes `games/<game>/controls.json` and copies the report
into the ROMFS, then merges the recommended input mapping into
`game.ini` and `romfs/game.ini`. Use
`make analyze-controls GAME=demo SWF="path/to/game.swf"` to review a report
without applying it, or add `APPLY=1` to merge the recommendation. The runtime
accepts mappings such as `A=space`, `DPAD_LEFT=a`, `START=enter`, and `B=escape`.
`[keys]` also accepts `CIRCLE_UP/DOWN/LEFT/RIGHT`, `ZL`, `ZR`, and
`CSTICK_UP/DOWN/LEFT/RIGHT`. The Windows host maps Z/X/C/V, Q/E, Enter/Shift
and the arrow keys to the same configured controls as the 3DS; 1/3 and I/K/J/L
stand in for ZL/ZR and the C-stick.
Simultaneously held keys and multiple press/release events are preserved.
Static analysis cannot see text baked into images or guarantee that a suggested
key has the expected in-game action, so verify each proposed layout in the game.
To scan a directory of source movies in one pass, use
`make analyze-all-controls SWF_DIR="../game swf"`. It creates one JSON report
per SWF and an `index.json` summary in `controls-reports/`; duplicate-numbered
files such as `3 (1).swf` are named `3-1.json`.
On 3DS, the lower screen shows the active mapping and touch buttons for
unmapped controls; tap its header to edit mappings. Touch input continues to
move and click the pointer in touch, stick, and D-pad modes. Press L+R+SELECT
for the debug panel, or L+R+START to pause and adjust volume, zoom, cursor
mode, and controls. Runtime-observed key codes are learned in
`learned_keys.json` under `sdmc:/3ds/flash3ds/<game>/`; manual mappings are
saved in that same directory's `game.ini`, which overrides the read-only ROMFS
configuration.
ZL/ZR and C-stick mappings use physical inputs only on New 3DS; other models
expose those keys as touch buttons.
When the game is on the upper screen, tap ZOOM at the right of the lower-screen
header for a 1.6x view of the same scene. Tap the zoom header or press B to
return; hold L and move the Circle Pad to pan. This does not move or resize
game elements.
The magnifier is unavailable when the game itself uses the lower screen.
Detailed diagnostics are hidden until L+R+SELECT is pressed.
Linear texture filtering is enabled on 3DS; it can soften pixel art, so compare
the result on the target console.

PNG texture conversion uses RGBA5551 to avoid ETC1 artifacts on 2D artwork;
JPEGs use ETC1. To preserve full 8-bit color and alpha on selected images,
create `romfs/rgba8-textures.txt` with one PNG/JPG path per line, relative to
`romfs` (for example `images/menu.png`). RGBA8 uses substantially more memory;
add only textures that need it. Editing or removing the manifest triggers
reconversion on the next build.

## Runtime API

`runtime/include/flash3ds.h` exposes config loading, initialization, movie
loading, hooks, timeline controls, input queries, and save read/write. Game
specific behavior can be added in `hooks.cpp`. Save writes are staged through
a temporary file; replacing an existing save keeps its previous contents in a
sibling `.bak` file. If the primary save is missing, reads fall back to that
backup.

The runtime currently supports:

- FWS, CWS and ZWS SWF containers.
- JPEG2/3/4 (including JPEG4 PNG/GIF payloads) and common lossless bitmaps.
- `DefineVideoStream`/`VideoFrame` codecs 2–5 are transcoded offline by FFmpeg
  into frame bitmaps; local Sorenson/H.263 and ScreenVideo samples were decoded,
  while VP6/VP6A still need real-stream validation. This does not implement
  runtime `NetStream` playback.
- Local `ImportAssets`/`ImportAssets2` resolve exported bitmaps, sprites,
  buttons, edit-text fields, and sounds, including graphic/sprite dependencies
  during conversion. Network imports and font/class symbols remain unsupported.
- AVM1 `loadMovie` and `MovieClipLoader.loadClip` can load a preconverted F3DT
  timeline from `romfs:/movies/<name>/timeline.bin` into an existing MovieClip.
  Put that movie's images and sounds in sibling `images/` and `sounds/`
  directories. This is synchronous local loading, not raw SWF or network loading;
  root-level targets and `_levelN` are not supported.
- A root timeline with simple shape definitions, placements, removals and
  `ShowFrame`, including nested sprite timelines and basic `PlaceObject3`
  character/matrix fields.
- Per-frame `SetBackgroundColor` rendering and `StartSound` events, including
  SWF loop counts, `SyncStop` and `SyncNoMultiple`; the loader remains
  compatible with F3DT v1–v17; v9 adds placed bitmap references, v10
  stores each active MovieClip's timeline frame, v11 stores SWF symbol linkage
  names, v12 stores independent frames and scripts for linked sprite symbols,
  v14 stores the retained display tree, and v15 preserves the source SWF version.
  v17 preserves editable-text font family and paragraph leading.
- A limited AVM1 interpreter for root and retained sprite scripts: timeline controls, stack values and
  basic arithmetic/comparison, variables, constant pools, registers, Flash
  double values, object/array literals, property reads/writes, and conditional
  and unconditional branches. The converter retains each `DoAction` block and
  marks it executable only if every instruction and branch target is supported;
  otherwise the whole block is skipped. Unsupported opcode counts appear in
  `conversion-report.json`.
- Basic AVM1 functions (`DefineFunction`, `DefineFunction2`, `CallFunction`),
  local variables, returns, function arguments and per-function registers;
  basic constructors for `Array`, `Object`, `String`, `Number` and `Boolean`;
  and common operators such as strict equality, modulo and string addition.
  `DefineFunction2` supports preload/suppression flags, parameter registers,
  basic `super` handling, and bounded lexical capture of function-local variables.
- Basic AVM1 `CallMethod` support for string case conversion, search, character
  access, slicing and splitting; array `push`, `pop`, `shift`, `unshift`,
  `reverse`, `slice`, `concat`, `indexOf`, `lastIndexOf`, `join`, `splice`,
  `sort` and `sortOn` (including per-field option arrays); object
  `hasOwnProperty`, `watch` and `unwatch`;
  and MovieClip playback, `getNextHighestDepth`, `getDepth`, `getBounds`,
  `localToGlobal`, `globalToLocal`, `createEmptyMovieClip`, `removeMovieClip`,
  `duplicateMovieClip`, `attachMovie`, `swapDepths` and bounding-box `hitTest`.
  Dynamic clips can be attached from exported sprite symbols, duplicated,
  removed, moved, hidden and reordered. Linked standalone symbols retain their
  frame visuals and frame/init actions; nested display content is flattened.
- `With` blocks use a bounded dynamic property scope for script objects and
  MovieClips; `SetTarget`/`SetTarget2` provide basic `tellTarget` target changes.
  Built-in Flash clip classes and the full AVM1 prototype model are not
  implemented.
- Basic `NewMethod` user-function constructors, `Enumerate`/`Enumerate2` over
  visible own and inherited object properties (and own MovieClip properties),
  `Trace` (discarded), and common string/number conversion bytecodes are
  supported. Constructor prototypes and some legacy string-encoding edge cases
  remain incomplete.
- User-defined constructor prototypes support inherited property lookup, `Extends`,
  and `InstanceOf`; MovieClips are instances of `MovieClip` and `Object`, and
  filter subclasses participate in the `BitmapFilter` hierarchy. The rest of the
  built-in Flash class hierarchy is not modeled.
- Function calls support `call`/`apply`; function-local `arguments` exposes
  indexed arguments, `callee` and the active `caller`. Objects and MovieClips
  support `watch`/`unwatch`, dynamic `__resolve`, `ASSetPropFlags` read-only,
  hidden and non-deletable flags, and MovieClip `_lockroot`. `eval` handles
  bounded expressions, member/index reads, arithmetic, comparisons, logical
  operators, ternaries, calls and simple assignments/sequences; it does not
  implement control-flow or declarations. `_global` is a distinct global
  object, while `_level0` aliases the root MovieClip.
- String indexing and length use UTF-16 code units, `fromCharCode` handles
  surrogate pairs, and Number formatting includes `toFixed`, `toExponential`
  and `toPrecision` within bounded precision.
- `AsBroadcaster.initialize` and listener dispatch work for script objects and
  MovieClips. `Key` and `Mouse` expose listener registration. `MovieClipLoader`
  exposes listener/progress methods, but dynamic SWF loading deliberately fails
  with `false` and an `onLoadError` notification.
- `System.capabilities` reports the stage/player's limited capabilities.
  `ExternalInterface.available` is false; calls have no browser bridge.
  `System.security` methods do not enforce a browser sandbox.
- `Selection` stores focus and text-selection indices for script access.
  `ContextMenu`/`ContextMenuItem` expose basic properties, but no host menus or
  editable text selection are rendered.
- `LocalConnection` sends between named connections within this runtime.
  `XMLSocket`, `NetConnection` and `NetStream` fail softly because networking
  and streaming are unavailable; `Video` and filter objects are constructible
  but are not rendered.
- AVM1 bitwise operations and `StringGreater` are supported with 32-bit integer
  conversion and bounded shift counts.
- The `Math` object provides common constants and trigonometric, rounding,
  power, min/max, and random methods; Flash's full coercion and random-seed
  behavior are not reproduced.
- `GetURL` and `GetURL2` consume their bytecode and operands without opening a
  browser, loading another SWF, or submitting variables.
- `RemoveSprite` and `removeMovieClip` hide clips from the display list;
  timeline clips return when the root advances to a new frame. `Throw` and
  `try`/`catch`/`finally` are implemented for bounded AVM1 action blocks.
- Nonzero action records following an intermediate `ActionEnd` are recovered as
  one block. A branch to an invalid byte offset safely stops that script.
- Pointer dragging for active named MovieClips supports start/end, pointer
  offsets, and optional rectangular bounds; nested parent transforms and
  center locking are approximate.
- Basic sprite `ClipActions` run on load, enter-frame, pointer press/release,
  rollover/rollout, drag-over/drag-out and release-outside, as well as Windows
  `KeyDown`/`KeyUp`/`KeyPress`; `Initialize` fires once and `Unload` fires when
  a retained clip leaves the active display list;
  3DS face and direction buttons map to a small Flash key-code set. Specialized
  mouse events remain incomplete.
- Per-game `[keys]` mappings cover face buttons, shoulders, triggers, D-pad and
  New 3DS C-stick; `F3DPlatformInput` preserves simultaneous held keys and all
  key transitions from each poll. The host uses matching keyboard controls.
  `Selection.setFocus`, Tab/Shift+Tab navigation using `tabIndex`, TextField
  focus indication, and MovieClip/button `useHandCursor` are supported. On 3DS,
  tapping an editable TextField opens `swkbd`; read-only and non-selectable
  fields are respected.
- AVM1 `DefineFunction`, `DefineFunction2`, `CallFunction`, local variables and
  returns, with per-call argument and register storage. Common global helpers
  such as `Number`, `String`, `Boolean`, `parseInt`, `parseFloat`, `isNaN`,
  `isFinite`, `trace`, `getBytesLoaded` and `getBytesTotal` are recognized.
  The byte-count helpers report 100 for preconverted F3DT movies, which are
  loaded synchronously before AVM1 scripts execute.
- RGB and alpha multiplier and additive terms from `PlaceObject2`/`PlaceObject3`
  `CXFORMWITHALPHA` are applied to solid-fill colors, including through nested
  sprites; the Windows renderer composites the resulting alpha for rectangles
  and rotated quadrilaterals.
- Uncompressed little-endian 8/16-bit PCM, SWF ADPCM decoded by the converter,
  and MP3/Nellymoser sounds transcoded offline by FFmpeg to PCM WAV. The host plays WAV through WinMM;
  the 3DS uses NDSP with up to 24 voices and an 8 MiB PCM limit per sound.
  Both backends support multiple active voices, master volume, and per-`Sound`
  volume; AVM1 `StopSounds` stops active voices on both platforms. SWF
  `SoundStreamBlock` tags for PCM, ADPCM, and MP3 are concatenated into a
  continuous WAV asset per stream and started on the first frame; MP3/ADPCM
  decoding still happens during conversion, and timeline pause/seek does not
  resynchronize or pause the playing stream.
  `StartSound` in/out points and envelopes are applied to event WAVs at conversion.
- Closed vector contours in `DefineShape`/`2`/`3`/`4` are rasterized into
  textures with 2x supersampling. Solid and multiple fills, linear/radial
  gradients (including pad/repeat/reflect spread), and bitmap fills (including
  fill matrices, repeat/clipped modes, and smoothing modes) are supported.
  Stroke widths and `DefineShape4` cap/join styles are rasterized; gradient/
  bitmap stroke fills and unsupported or open geometry remain approximate or
  fall back to bounds.
- Directly placed JPEG2/JPEG3/JPEG4 and lossless SWF bitmaps are decoded/exported
  as image assets and rendered as textures. JPEG3/JPEG4 alpha is preserved for
  JPEG payloads; JPEG4 deblocking and PNG/GIF payloads are not handled. Images
  are resized to the 3DS texture limit when necessary.
- `DefineEditText` fields preserve their SWF font family, fractional font size,
  bounds, paragraph leading and AVM1 variable names. Variable-bound fields read
  and update their AVM1 variables, and empty fields remain available for runtime
  text updates. Supported `DefineFont2`/`DefineFont3` outlines are exported as
  TTFs and compiled to BCFNT for 3DS; other embedded-font tags, missing glyphs
  and advanced HTML styling can still fall back or be approximated.
- `DefineText`/`DefineText2` glyph codes are resolved through `DefineFont2`/
  `DefineFont3` code tables and rasterized into texture assets with a system font.
  Embedded glyph outlines, per-glyph positioning, and exact font metrics are
  approximated.
- Stage dimensions and playback rate are taken from the converted movie, then
  fitted to the selected host/3DS display.
- 1-based `gotoAndPlay`, play/stop, root and nested timeline labels with
  `GotoLabel` and `GotoFrame2`, and basic `SetTarget`/`SetTarget2` path changes,
- `DoInitAction` once per converted MovieClip instance, before its first frame
  `DoAction`,
  hooks, pointer/buttons and per-game saves.

Shape geometry is rasterized for supported closed contours; open or unsupported
geometry can still fall back to rectangular bounds. Nested and root rotations
transform the resulting texture approximately.
Nested `DoAction` blocks execute with per-instance
`this`, `_parent`, and names/paths for active sprite instances.
Child `_x`, `_y`, scale, alpha, visibility, rotation and depth edits affect the
flattened visuals approximately. `gotoAndStop` can select a child frame when
that frame appears elsewhere in the converted root movie; frames outside that
range fall back to the current flattened visual. Exported attached symbols have
their own flattened frame visuals and frame actions. Their internal child clips
are flattened, so they do not have separate instance state. Child playback uses
the movie frame rate and can continue while the root timeline is stopped.
Script-created drawing and text clips are painted parent-first and in ascending
signed depth, including negative depths; interleaving those clips with legacy
flattened timeline rectangles remains approximate.
Open or unsupported shape contours can still fall back to rectangular bounds;
specialized `DefineShape4` cap/join styles remain approximate.
All eight `PlaceObject3` filter IDs are parsed and rasterized for direct shapes and
flattened primitives. Filters on a sprite's direct children are composited as a group
when they share one clip context. Pass counts and some compositing/knockout details
remain approximate; mixed-context group filtering and live filter changes are not
implemented. Blend modes 3–14 are baked for static flattened items in one clip context,
including direct sprite children.
Mixed nested contexts, interactive redraws and grouped `Layer` blending are not
composited.
Morph geometry and embedded font outlines are also approximate or unsupported.
Advanced dynamic text formatting/scrolling,
runtime MP3/ADPCM stream decoding and exact stream/timeline resynchronization,
full `ExternalInterface` integration and browser security,
networked `XMLSocket`/`NetConnection`/`NetStream`, rendered `Video` and script-assigned
`MovieClip.filters`,
`_levelN` other than `_level0`, and several less common pointer events,
advanced closure semantics and many built-in methods remain unsupported. The
converter preserves SWF source versions 1–10 in F3DT v17 and the runtime
decodes pre-v6 AVM1 strings as Windows-1252; this does not certify complete
version-specific SWF/AVM1 behavior.
Root and child MovieClip properties/playback have basic AVM1 context support.
Child transform composition remains approximate because geometry is flattened,
and AVM2 instructions remain unsupported.
AVM1 object literals and arrays have bounded generic properties and basic array
string coercion. They do not model every Flash built-in class, and full
ActionScript coercion semantics are not implemented. The runtime is not a
general Flash Player or a complete ActionScript interpreter.

## Compatibility limits

The fourteen local SWFs checked during development include AS3 movies at
640x480/40 fps with only two root frames. Their content is driven by `DoABC`,
so the current converter still produces no visible root rectangles for them.
The two local Papa's Cheeseria SWFs are in this unsupported AS3 group. The
`10.swf` sample is 700x400 at 30 fps, with 2,144 root frames, 1,265
ActionScript tags, and 324 sound definitions (37 MP3, 284 Nellymoser and 3
ADPCM). FFmpeg exports MP3/Nellymoser when available; the three ADPCM sounds
now decode to PCM. Several samples also use bitmap/text/font assets,
filters, alpha color transforms and streamed audio. Converting rectangles from
their timelines is not evidence that a movie is playable: ActionScript and
many display features are still missing. All fourteen contain a
`SetBackgroundColor` tag and define sounds. This does not execute game
ActionScript or guarantee that a complete game is playable.

## Credits

Certaines optimisations et approches de rendu 3DS de Flash3DS s'inspirent de :

- [FlashPorter](https://github.com/flashporter/flashporter) (gestion des `blendMode` sur PICA200, mise en cache par génération de `BitmapData`, inline `fminf`/`fmaxf` et organisation du pipeline GPU 3DS).
