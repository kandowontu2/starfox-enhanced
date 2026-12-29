# Star Fox 2 localization

The existing Enhanced language IDs are reused: English, Japanese, German,
French, Spanish and English (Europe). English (Europe) shares the English
script. The user-generated companion remains the common English source build;
the selected text overlay is applied before constructing its CPU/GSU session.
Changing language never changes sound data, gameplay code or simulation rate.
The title/difficulty renderer's verified two-byte font address operand is
retargeted from its English-only alphabet to the localized native font.

## Imported and added text

The pinned source includes complete, aligned English and Japanese scripts with
216 records. Its optional Aeon Genesis English script is retained in the source
catalog for provenance; it is not a new language option. German and French
configuration flags are marked unused upstream. The old German include is Star
Fox 1 dialogue inside inactive code, so it does not count as an SF2 translation.

`assets/localization/starfox2-dialogue.json` imports the real source scripts and
the complete authored German, French and Spanish translations. A full agent
linguistic review compared all 216 records and all added labels against the
source; [the review](STARFOX2-TRANSLATION-REVIEW.md) records corrections, verified
control differences, input hashes, and validation. Independent fluent-speaker
acceptance remains pending. The native
message records cover radio dialogue, mission instructions, Walker controls,
warp/continue/yes-no prompts and the menu/difficulty strings in that table.
The intentionally empty message and right-arrow control record remain intact.

The overlay relocates records into unused space in their existing LoROM bank,
retains each speaker and sound-class pair and updates the original pointer
table. It installs the source Japanese font or compact 8-row Latin dialogue
fonts built from the existing licensed Misaki font and source button icons.
The compact fonts fit the cartridge's fixed 39-pixel message box. A separate
title font retains the source's 12-row ASCII; accents are composed from that
alphabet. Both Latin fonts fit inside the original 3235-byte native font slot. Source wrapping
and message progression consume the translated records normally. It neither
clips text to the original English byte count nor relies on host subtitles.

German, French and Spanish also have 14 direct HUD/end-card records and 19
credit roles or prompts. Staff names are retained. Credit rows are relocated
through their existing relative pointer table, preserving font/color flags and
blank rows. These older small-font paths use the source's uppercase ASCII style;
dialogue fonts retain accents. Japanese keeps the upstream English labels in
these paths, as its source does.

## Raster artwork

Japanese, German, French and Spanish have 85 translated raster regions and five
translated sprite-word families across 12 source archives: title prompts, pilot/aircraft selection, controller layouts,
records/results, initials, map and gameplay HUD, pause and system warnings.
The source decompressor consumes repacked archives relocated into verified empty
ROM banks. Native palettes, tilemaps, loaded tile footprints and source DMA
lengths remain intact. Guarded address operands select the translated archives;
there is no replacement renderer or host subtitle layer.

READY, TARGET, ENEMY GONE and clear/total-time wording use a verified private
16-tile pool and nine guarded OAM table replacements. Numeric components shared
with the original alphabet remain byte-identical. Sprite counts, palettes,
priorities, READY animation sequencing, DMA sizes and VRAM layout are preserved.
Expanding W0 into byte VRAM E000 is unsafe because BG2 occupies E000..FFFF;
this implementation does not expand it. [The artwork audit](STARFOX2-ARTWORK-AUDIT.md)
and `assets/localization/starfox2-coverage.json` record the source-consumer proof.

## Regeneration and checks

```powershell
python tools/import_starfox2_localization.py
python tools/check_starfox2_artwork.py --generate-localization
python tools/audit_starfox2_localization.py
```

Run regeneration after changing either the pinned source build or translation
data. The generated overlay binds to the assembled source CRC and native font
slot. A mismatch fails explicitly instead of writing into a different build.
The standalone localization test executes the original GSU wrapped-text routine
for all 216 messages in each added locale at native map/radio widths. It checks
glyphs, blank/control records, whole-word fit, actual credit fonts and row widths,
all added Latin dialogue's 39-pixel box height, same-bank bounds, the exact
font-address operand and unchanged unrelated bytes.
The artwork test runs the real source GSU decompressor on every translated stream
and verifies all pointer guards and byte changes.

`tools/check_starfox2_localized_scenes.cpp` captures actual menu, difficulty and
briefing flow in all five distinct locales, plus an isolated source-GSU radio render.
The latter confirms native glyph readability independently of presentation.
The real Pepper briefing now renders with all five languages and fits its box;
the source English native VRAM matches the local SNES reference at message
1/counter 24 after the shared VMAIN increment fix. Independent fluent-speaker
and full scene acceptance remain necessary before calling these authored
translations release-ready. The reviewed added Latin scripts execute source
GSU wrapping with a maximum text height of 26 pixels at both native map and
radio widths. Source Japanese reaches 38 pixels at the native map width and
fits its fixed 39-pixel box; source radio boxes use computed heights.
