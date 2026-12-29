# Star Fox 2 translation review

All 216 message records were reviewed in German, French, and Spanish against
the pinned English and Japanese scripts, including the empty record 84 and
the right-arrow control record 108. All 14 direct label/end-card records,
19 credit roles/prompts, 85 raster regions, and five sprite-word families were
also reviewed. This was an agent linguistic review; independent fluent-speaker
acceptance and full scene playthroughs remain pending.

The input hashes and exact reviewed message IDs are recorded in
[starfox2-review.json](../assets/localization/starfox2-review.json). The importer
and coverage audit mark the review stale if a reviewed translation input or
reference script changes. Generated font and archive data remain bound to the
pinned ROM CRC.

## Corrections

The review corrected 195 locale cells across 75 message IDs. It retained the
source speaker/sound metadata, proper names, button tokens, empty message, and
arrow control. The main corrections were:

- Carrier terminology is consistent between French dialogue and HUD artwork;
  the German launch notification no longer says an attack force was started.
- The Japanese interplanetary missile wording and its destination are explicit
  in the opening briefing and relevant warnings.
- Magma is a terrain hazard, rather than a planet name. French and Spanish
  grammar now reflects that meaning.
- Partner tips address the active pilot consistently. The shield tutorial
  identifies generators around the base, and the missile/cannon warning
  explicitly calls for destroying the carrier.
- Andross's smug taunts and Wolf's criticism of Pepper's influence follow the
  Japanese meaning. Wolf introduces himself as Wolf, rather than naming himself
  after his entire Star Wolf team.
- The escape exchange mentions the near shared crash and Fox asking his
  partner to trust his skill. Switching pilots means taking control of the
  partner, rather than physically exchanging positions.
- Roll instructions explain deflecting shots; homing-shot instructions specify
  locking on; the secret destination is a colony, as in the Japanese source.
- UI changes include idiomatic score-selection and continue prompts, the
  French Start prompt, Spanish crash/game-over wording, clearer German defeat
  wording, and accurate executive-producer/tool-programmer credit roles.

The English and Japanese source text remains available in the generated
catalog, so editorial differences are visible rather than overwritten.

## Control differences resolved from implementation

| Record | Source difference | Resolution and evidence |
|---|---|---|
| 206 | English says double-tap the directional pad; Japanese says hold it. | Both work. `ASM/KPLAYER.ASM:2587` checks a second directional trigger, and its held-direction counter at line 110 also enables the dash. The translations retain the English double-tap instruction. |
| 207 | English says Y to jump; Japanese says A. | Both are valid default-layout jump buttons: `INC/TALCS.INC:1995` maps `pad_jump` to A and `pad_jump2` to Y; `ASM/KPLAYER.ASM:438` checks both. The translations retain Y. |
| 213 | The second jump instruction says B. | Intentional alternate-layout instruction. `PATH/PATHDATA.ASM:751` substitutes message 213 for 207 when `player_controltypeABXY` is nonzero. `ASM/PLAYER.ASM:2274` applies the matching input remap. The translations retain B. |

The source Japanese menus use localized Japanese labels. The small direct 3D
labels/end cards and staff roles retain the upstream Japanese build's English
style. The tiny shared French READY sprite retains `PRET`: adding its accent
would exceed the verified 16-tile alphabet pool. Dialogue and raster paths that
have accented glyphs retain French accents. Staff names and branding remain
unchanged.

## Native box widths and Japanese height

The earlier localization test inferred consumer width from message number:
records 1-94 used 127 pixels and later records used 110. That heuristic
incorrectly assigned map messages to a narrow radio width. The test now
executes **all 216 records at both actual source text widths**, with a symbol
guard verifying those widths:

- Map text uses 127 pixels (`MARIO/MMESSAGE.MC:85`), inside a fixed 39-pixel
  map box (`mdraw_map_messagebox`). Every Japanese record fits that fixed box;
  its maximum text height is 38 pixels.
- Radio text uses 112 pixels (`ASM/FRIENDS.ASM:21`). Radio box height is
  calculated by `mStringHeight` and passed to `mprintboxmessage`; it is not
  capped at 39 pixels. The source's adjustment around 38 in that routine
  changes the computed border height rather than imposing a maximum.
- Main menu/score text uses 255 pixels (`ASM/CLEAR.ASM:528`). The all-record
  narrow-width checks are conservative for these menu labels.

Forcing every Japanese record into a radio-width test reaches 64 pixels at
IDs 9, 136, and 182. ID 9 is opening/map dialogue; ID 182 is explicitly the
`wolfappear` map trigger in `ASM/MESDATA.ASM:40`. No direct active message
consumer for ID 136 was found in the pinned source. These measurements do
not demonstrate clipping in their native map path: all three fit at 127
pixels. Japanese source text and font are preserved. The test proves wrapping
and fixed-map-box fit; complete in-scene placement remains part of playthrough
acceptance.

## Validation

Regenerated the native dialogue/font header, dialogue catalog, localized artwork
header, artwork manifest, and coverage inventory. The generator passed glyph,
rectangle, native-font-slot, and source-archive identity checks.

Built the existing `starfox2_localization_tests` and `starfox2_artwork_tests`
targets in `build/validation/active/core` and ran:

```powershell
ctest --test-dir build/validation/active/core -R '^starfox2_(localization|artwork)$' -V
```

Both passed. Localization executes the original source GSU wrapped-text routine
432 times per locale: every record at map and radio widths. German, French,
and Spanish each reached a maximum 26-pixel text height at both widths, within
the fixed map box's 39-pixel limit. Tests also check whole-word widths, exact
title-font operands, actual credit fonts/widths, same-bank bounds, control
records, speaker data, and unchanged unrelated gameplay/audio bytes.

The artwork test executes the source GSU decompressor for all 12 translated
streams in each locale and verifies pointer guards and unchanged unrelated
bytes. A long Spanish credit role was shortened to `PROG HERRAMIENTAS 3D` to
fit the original font's width and uppercase-only alphabet. No source music,
simulation code, or runtime input behavior was changed by this review.
