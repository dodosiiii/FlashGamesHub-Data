# Flash3DS – AVM1 Emulator Status (~73% complete)

> Updated Dec 2, 2026; 78 Python tests, C++ runtime tests, Win32 input-message tests, headless playback of 6 game profiles, and a devkitPro ARM build pass. Physical 3DS input/audio have not been device-validated. The requested threshold is at least 80% of documented checklist items complete in each area, with test evidence for behavior testable here; device-only checks remain unverified. This threshold is not met. The percentages below are legacy estimates (overall is their simple average), not a checklist-based measurement. An API that exists but is bounded, stubbed or fail-soft doesn't count as complete. AVM2/AS3 is out of scope.
> Legend: `[x]` done, `[~]` partial, `[ ]` missing.

## Progress
| Area | Progress | Notes |
|---|---:|---|
| AVM1 opcodes | 100% | All 101 named actions recognized by the converter and runtime filter. Reserved/invalid codes rejected. External or backend-dependent effects are bounded. |
| Standard library / classes | ~71% | Large subset present, several APIs partial. |
| Object model | ~75% | Prototypes, inheritance, `instanceof`, dynamic properties and bounded lexical closures retaining locals across calls. Full Flash semantics remain incomplete. |
| Rendering | ~66% | Vector fills, gradients, bitmaps and strokes; static text rasterization honors SWF glyph advances, text-matrix translation/scaling and baselines; 3DS dynamic text keeps the requested vertical font height and uses the runtime's 0.55×font-height width estimate. Bitmap and single-child static-sprite ClipDepth masks are applied in flattened output; all 8 static filter types rasterized with bounded settings; direct single-context clip filters; blend modes 3–14 composed within single-context static frames; scale9 on flattened one-child bitmap-backed sprites. Animated/complex sprite masks, interactive masks, composite movieclip scale9, complete morphs, nested groups and embedded typography remain incomplete. |
| Audio | ~80% | Multi-voice PCM playback, mixer/per-Sound volume, continuous WAV playback for SWF stream blocks, and baked event envelopes. Codec decoding is offline; timeline pause/seek resynchronization is missing. |
| Input | ~95% | Host cursor modes and five game input profiles are headlessly exercised. Physical 3DS cursor verification remains. |
| Tests | ~50% | 76 Python tests, C++ runtime tests, host input tests and headless playback pass. Converter acceptance is checked for all 101 AVM1 opcodes, with malformed operands rejected for all 19 long actions; API/runtime-edge coverage is still thin. |
| Tooling / packaging | ~43% | Converter and project scripts exist. No CIA pipeline. |
| Formats / loading | ~78% | Offline video frame decoding, local bitmap/sprite/button/edit-text/sound imports and preconverted F3DT loading into MovieClips. Raw SWF runtime loading, imported font/class symbols and device validation remain. |
| **Overall** | **~73%** | |

## Opcodes (100% of valid actions)
- [x] `0x08 ToggleQuality`, `0x0F Less`, `0x45 TargetPath`, `0x89 StrictMode`
- [x] `0x83 GetURL` / `0x9A GetURL2` (decoded, external navigation neutralized)
- [x] `0x8F Try`, `0x2B CastOp`, `0x2C ImplementsOp`, `0x24 CloneSprite`
- [x] `0x13 StringEquals`, `0x15 StringExtract`, multibyte ops `0x31/0x35/0x36/0x37`
- [x] `0x8A WaitForFrame`, `0x8D WaitForFrame2`, `0x9E Call`, `0x2D FSCommand2`
- [x] `with`, `tellTarget`, `enumerate` / `enumerate2`
- [x] `ActionDefineFunction2` (SWF 1–10 kept, version-specific behavior incomplete)
- [x] Converter acceptance subtest for each of the 101 supported opcodes using minimal valid operands
- [~] Independent runtime behavior and malformed-operand edge tests for every opcode remain incomplete

## Classes / APIs
- [x] `Color`, `ColorTransform`, `Matrix`, `Point`, `Rectangle` (subset)
- [x] `TextFormat`, `createTextField` (limited formatting/editing)
- [x] `LoadVars`, `XML`, `Error`, `BitmapData` (no network loading, no advanced ops)
- [x] Drawing API (`beginFill`, `lineTo`, `curveTo`, ...) (flattened/approximate rendering)
- [x] `Object.addProperty`, `Math`, `Key`, `Mouse`, `Stage`, `Date`
- [x] `attachMovie`, `duplicateMovieClip` (nested clips flattened)
- [x] `hitTest`, `getBounds`, `localToGlobal` (geometric approximations)
- [x] `extends`, `super`, user `instanceof` (native Flash hierarchy incomplete)
- [x] `Function.apply/call`, `arguments.callee/caller`, bounded lexical capture of function-local variables
- [x] `ASSetPropFlags`, `watch/unwatch`, `__resolve`, `_global`, `_lockroot`
- [x] Common `Array` methods (`sort`, `sortOn`, `splice`, `concat`, ...)
- [x] `AsBroadcaster`, `Key.addListener`, `Mouse.addListener`
- [x] Compat report (`compat-report.sav`) and fail-soft handling
- [~] `loadMovie` and `MovieClipLoader.loadClip` synchronously load preconverted local F3DT movies into existing MovieClips; raw SWF/network loading, root targets and `_levelN` remain unsupported
- [~] `Sound`, `SharedObject`, `setInterval` (limited backend/timing)
- [~] `eval` handles bounded expressions only
- [~] `_level0` present, other `_levelN` not loadable
- [~] `String`, `Number`, `Boolean`: common methods, coercions/encoding not fully Flash
- [~] `MovieClipLoader` reports synchronous start/progress/complete/init/error events; no asynchronous byte progress
- [~] `ExternalInterface` unavailable, limited `System.capabilities`, `System.security` has no sandbox
- [~] `Selection`, `ContextMenu`: objects exist, no editable selection or host menus
- [~] `LocalConnection` same-runtime only, `XMLSocket` has no network
- [~] `NetConnection` / `NetStream` fail-soft, `Video` constructible but not rendered
- [~] Filter classes are constructible/fail-soft; script-assigned `MovieClip.filters` are not drawn. A bounded subset of static `PlaceObject3` filters is rasterized during conversion
- [ ] Exhaustive standard library coverage and API tests

## Rendering
- [x] Linear/radial gradients and bitmap fills (supported cases)
- [~] Rotation/skew: matrices and 8-point polygons, nested clip composition approximated, including gradients
- [~] Dynamic text: font family, size and leading are retained; host can privately load bundled fonts and 3DS resolves packaged aliases to per-game BCFNT subsets. Exact embedded SWF font glyphs and user-selected fonts not present in the pack remain unsupported
- [~] `ClipDepth` masks: rasterized shape alpha is applied to flattened frame items, preserving the silhouette where the mask has a bitmap asset. Interactive runtime masks and hit testing still use bounds; rotated/skewed mask geometry and unsupported/non-rasterized masks remain approximate
- [~] `PlaceObject3`: all 8 filter IDs rasterize, including glow/bevel. Common blur/shadow radii and offsets scale with flattened placements; filters on direct single-context sprite/button groups are baked after group composition. Pass count, some compositing/knockout details, large convolution matrices, mixed-context groups and live interactive filter changes remain approximate or unsupported
- [~] Blend modes 3–14 are composited when all contributors share one static clip context, including a sprite's direct children. Mixed child contexts, interactive redraws, grouped `Layer` mode and alpha edge cases remain incomplete; cross-backend output needs visual validation
- [~] `DefineMorphShape`: per-frame bounds/solid color interpolation. No edge/style/gradient/bitmap morphing
- [~] Geometry and strokes: open paths closed, Shape4 strokes with solid/gradient/bitmap fills. Curves are sampled, advanced styles approximate
- [~] `htmlText`: entities and line breaks (`br`, `p`, `div`, `li`), `scrollV`/`maxscroll`/`bottomScrollV` with approximate line measurement. HTML styles incomplete
- [~] Negative depths sorted in some paths, z-order not fully consistent
- [~] Anti-aliasing depends on backend, dirty rects and 3DS optimization not validated
- [~] Bundled fonts and aliases are exported for referenced families; exact SWF-embedded fonts/glyphs remain unsupported
- [~] `scale9Grid`: `DefineScalingGrid` is parsed for sprites/buttons and applied in flattened output when the symbol has exactly one non-rotated bitmap-backed child. Multi-child groups, rotated transforms and interactive runtime resizing are not handled; `cacheAsBitmap` remains unsupported
- [ ] Reference-scene image validation on host and 3DS

**Suggested order to close the gaps:** (1) mask silhouettes and shape-accurate hit testing, (2) real morph edge/style interpolation, (3) blend modes and filters on clips/groups, (4) embedded glyphs and metrics, (5) `scale9Grid` and `cacheAsBitmap`, (6) reference scenes and cross-backend validation.

**Work in progress (Dec 2, 2026):** flattened `ClipDepth` items now multiply their
alpha by the rasterized mask silhouette when a mask texture is available. This does
not yet change interactive-tree clipping or hit testing, and no completion claim is
made for masks. Flattened blur/glow/shadow baking also compensates radii for placement
scale (including nonuniform scale and shadow offset); convolution filters are applied
to flattened items and direct interactive placements; a `DefineScalingGrid` sprite with
one non-rotated bitmap-backed child is nine-sliced in flattened output. Composite
movieclip scale9 and interactive resize remain unsupported; nested group effects and mixed-context
modes are still missing. Ten Python cases cover triangular-mask alpha, nine-slice
bitmap sizing, scaled blur radii, convolution color/border handling, bevel and gradient
filters, the 12 standard blend modes, a nested static clip and a grouped blur. All 56
Python tests pass; visual output and 3DS behavior remain unverified. The rendering
estimate moves from ~48% to ~66% for these partial gains.

## Audio
- [x] Event sounds, repeats, stop, global volume
- [~] ADPCM decoded offline, MP3/Nellymoser transcoded offline via FFmpeg (not SWF streaming)
- [x] Host: WinMM multi-voice. 3DS: NDSP multi-voice with configured memory limits
- [~] SWF stream blocks (PCM/ADPCM/MP3) concatenated into continuous WAV assets and started on their first frame; `StartSound` ranges/envelopes baked into event assets. Runtime codec decoding and pause/seek synchronization are still missing
- [x] `SoundMixer` master volume/stopAll and per-`Sound` volume clamped to 0..100; runtime plumbing tested

## Input
- [x] `game.ini` `[input]` / `[keys]` mapping, `key_codes[]`, `F3DKeyMap`, `f3d_load_ini`
- [x] Cursor modes touch / stick / dpad
- [x] Per-game button analysis (`tools/analyze_controls.py` + tests)
- [x] Simultaneous held keys and multiple transitions per frame
- [x] New 3DS extras: ZL, ZR, C-stick
- [x] Windows host keyboard mapping and modal editable-text input, including accept/cancel
- [x] 3DS virtual keyboard for editable text fields
- [x] Focus, tab navigation, `useHandCursor` (within documented limits)
- [x] Host runtime cursor-mode, key transition and editable-text checks using Win32 messages
- [x] Headless SWF10 checks: Enter moves the fresh-save preloader to the `Click here to Start!` title screen; a separate name-entry test clicks the actual frame-4 field, accepts `PlayerOne` and verifies it is rendered. The title-to-game path and submission screen remain unverified
- [~] 3DS cursor code builds; physical touch/stick/d-pad behavior still needs device verification
- [x] Headless one-frame input playback for all 6 checked-in game profiles; validates configured action key and delivered A/pointer input

## Formats / loading
- [x] FWS, CWS (zlib), ZWS (LZMA)
- [x] JPEG2/3/4 and common lossless bitmaps, JPEG alpha kept (no deblocking)
- [x] `DefineBitsLossless2` (8/15/32-bit)
- [x] JPEG4 variants carrying PNG/GIF decoded offline
- [~] `DefineVideoStream` / `VideoFrame` codecs 2–5 transcoded to frame bitmaps with FFmpeg; local codec 2 and ScreenVideo samples pass, VP6/VP6A real streams and runtime `NetStream` remain unverified
- [~] Local `ExportAssets` / `ImportAssets` resolution for exported bitmaps, sprites, buttons, edit-text fields and sounds, including graphic/sprite dependencies; font/class imports remain unsupported
- [~] `loadMovie` / `MovieClipLoader.loadClip` load preconverted F3DT from `romfs:/movies/<name>/timeline.bin`; root targets, `_levelN`, raw SWF parsing at runtime and network loads are unsupported

## Tooling / QA
- [x] New-game template (`new_game.py`: copy, `game.ini`, `romfs`)
- [x] Placeholder icon/banner (`generate_placeholders.py`)
- [x] Python tests aligned with F3DT v17
- [x] C++ runtime and Windows input tests pass; the `test-rectangle` ARM 3DS build completes with devkitPro
- [~] Template has `main.cpp` / `hooks.cpp` / config, no `convert.json` or overrides system
- [~] AVM1 tests include a converter acceptance subtest for every supported opcode and malformed-operand cases for all 19 long actions; independent runtime and deeper operand-edge coverage remains incomplete
- [~] Headless smoke/input playback covers six profiles and validates an aggregated compatibility report; reference-image, full-game and 3DS device validation remain
- [ ] Automated, reproducible `.cia` build
- [ ] Citra tests, then real 3DS
- [ ] FPS/memory measurements on old and New 3DS

## Bug and observations
- [x] **`test-rectangle` black window: fixed.** The old `timeline.bin` (~13 MB) didn't match a single-shape report. A minimal reference SWF was added and the timeline regenerated (184 bytes, F3DT v16). The red scene now renders on host.
- [~] SWF 10's `SMASH` logo was missing because bitmap-fill rasterization treated matrix scales as twenty times smaller than SWF pixel coordinates. The converter now maps decoded bitmap pixels correctly and tiles repeat fills within the existing pixel limit; regenerated asset `images/289.png` visibly contains the logo, and headless runtime playback verifies the startup draw request. Host/device visual confirmation remains pending.
- [~] SWF 10's read-only, single-line menu labels now reduce their font only when the replacement font metrics would clip them; `View Controls` and `Click here to Start!` are covered by regression tests. The converted profile is refreshed, but its live visual appearance still needs confirmation.
- [~] The SWF 10 preloader's KeyDown handler now has a headless Enter-to-title check. The name-field check still selects frame 4 directly; the subsequent title/menu interactions and a playable match have not been verified.
- [~] The editable `newname` field uses a 25 px `LilyUPC` face in the SWF. No `LilyUPC` font is installed in this environment; the 3DS bitmap font remains an approximation. Its character width was narrowed to the runtime's existing 0.55×font-height text metric so a 9-character name fits the source field's ~144 px width.
- [~] The `3 (2).swf` fields request `Apple Casual`, `Verdana`, `Santa Fe LET Plain:1.0` and `Akbar`. Only Verdana is installed here, and the candidate ROMFS contains no matching font files. Windows can use installed families or bundled TTF/OTF files by their internal family names; 3DS needs the corresponding font bundled and exported as BCFNT. Exact rendering of the missing families remains unverified until those font files are supplied.
- [ ] The smoke test covers the core only, not window creation, real texture loading or a full game
- [~] Dynamic loading has a host integration test for rendered content and `MovieClipLoader` completion callbacks; full game/resource, path-security and device coverage is still missing
- [ ] The corpus has AS3/`DoABC` SWFs. They won't become compatible by adding AVM1 opcodes, so Papa's Cheeseria is out of scope while it stays AS3

## Tests run for this revision
- Python: **76 passed** (including minimal valid-operand acceptance for all 101 supported AVM1 opcodes, malformed-operand rejection for all 19 long actions, audio stream/envelope, rendering, video conversion, imported button/edit-text/sound coverage, SWF glyph-advance and text-matrix sizing, bitmap fill scale/repeat/clip coverage, bitmap/single-child-sprite alpha masks, fitted SWF 10 menu labels, variable-bound empty EditText preservation, and custom/system font-family lookup)
- Full SWF conversion smoke test: `game swf/10.swf` (SWF 8, 700x400, 30 fps) reconverted all 2,144 frames after the text, mask and bitmap-fill fixes; the latest report records 57,826 bitmap/text instances, 2,640 referenced bitmap assets exported, 325 audio assets, 20,603 executable root AVM1 timeline commands, and no skipped action scripts. The refreshed static flattened contact sheet in `build/swf-preview-10-scenes.png` shows complete `Main Menu`, `1-P Mode` and `Play More Games` labels; it is not a live runtime capture. The sprite-mask fix removes all 516 prior unsupported mask-character cases: 540 flattened mask silhouettes are applied, with zero unsupported or rectangular mask fallbacks. The checked-in report predates the EditText reporting fix; variable-bound fields are now retained for runtime rendering instead of being reported as unsupported. Host-runtime rendering and comparison with a running original SWF remain unverified.
- EditText variable-binding smoke test: `game swf/3 (2).swf` converts to F3DT v17 with 85 frames and 106 fields, with no unsupported EditText warnings. The regenerated candidate resolves Akbar, Apple Casual and Santa Fe to packaged font files, and its preview profile matches the SWF's 640x480, 50 fps stage. The previous GUI capture showed a malformed `_leve` fragment; menu interaction, name entry and full-game rendering remain unverified.
- Isolated `games/swf10` profile: regenerated from the latest converter at the source's 700x400 stage size, including measured font sizing for the clipped menu labels and nontransparent `SMASH` logo texture. The ROMFS contains 2,144 frames, 2,905 image files, 325 WAV files, and a 43.25 MiB `timeline.bin` (88.68 MiB total ROMFS); 2,640 bitmap assets are referenced/exported by the current conversion, with older unused files left in place. C++ headless playback loads it and delivers one configured A/pointer input; its compatibility summary reports no unsupported API calls for that first frame. This does not verify menu selection, a full match, or sustained gameplay.
- The game exposed a missing `ContextMenu` constructor: `new ContextMenu()` left `hideBuiltInItems()` targeting `undefined`. The runtime now initializes `customItems` and all eight built-in flags; the C++ regression checks their initial and hidden states and confirms those compatibility gaps are gone.
- Local FFmpeg smoke tests: **2 Sorenson/H.263 and 2 ScreenVideo frames decoded to PNG**; no local VP6/VP6A SWF fixtures found
- C++ runtime and Windows input tests: **passed**, including retained lexical closures, global `getBytesLoaded`/`getBytesTotal` results and gap-free compatibility reporting, preconverted local F3DT loading, rendered output, `MovieClipLoader` completion callbacks, playback for 6 game profiles, a headless SWF10 startup draw request for logo bitmap 289, a fresh-save Enter → title check, accepted/cancelled host text input, a headless click → bound-variable update → rendered-name check on SWF10's actual converted name field, and `Delete2` result handling. The regenerated `3 (2).swf` candidate completes 500 headless polls; the aggregate compatibility TSV is checked for all six profiles. Title-to-game progression, name submission, and a full match remain unverified
- `make -f Makefile.3ds GAME=test-rectangle`: **ARM compile/link passed** using `C:\devkitPro\msys2`; physical device validation remains outstanding
- `swf10` host executable: **build passed** after the AVM1 `Delete2` fix. With the candidate ROMFS as the working directory, the host renders the Duck Life 2 splash; launching without the candidate ROMFS configured does not load that game's assets. Menu progression and actual game input remain unverified.
- `swf10` 3DS package: **not built**. ARM objects and ELF linked when invoked directly, but the Make/MSYS build stopped while invoking the SMDH tool; no `.3dsx` or `.t3x` textures were produced.
- Action table comparison: **101 named actions**, none missing; converter acceptance tested for all 101
- Live host rendering: **partially verified for `3 (2).swf`** (Duck Life 2 splash captured; `_leve` text fragment visibly malformed). Live rendering of SWF10, full-game input progression, and comparison with the original SWF remain unverified.
- Not verified: audible host playback, Citra audio, real 3DS audio, or full game/resource loading
