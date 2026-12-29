# SF2 raster artwork audit

The pinned local source build has CRC32 `0d039bc0` (`PAL=0`, `janglish=0`,
`aeongenesis=0`, copyright year 1996). The diagnostic verifies the compressed
archives against both their local raw graphics and their exact end-pointer
positions in this ROM. It does not acquire or duplicate a cartridge image.

The generated candidate translates **90 labels in 12 archives** into
Japanese, German, French, and Spanish. It retains the original decoded sizes,
tilemaps, palettes, proper-name artwork, and branding. The font is the licensed
local Misaki Gothic; translations use abbreviations where a source label has a
small fixed width. No glyph is shrunk below the font's native pixel size.
There are 85 direct text rectangles and five word families assembled by nine
guarded OAM tables.

The complete inventory, exact native pixel rectangles, source tile indices,
translations, source/output checksums, and byte counts are in
[starfox2-artwork.json](../assets/localization/starfox2-artwork.json).
[starfox2_artwork.hpp](../include/starfox/localization/starfox2_artwork.hpp)
contains ordered non-overlapping byte deltas, not replacement copies of the
original graphics. Nine guarded data-only OAM table patches per locale remap the
shared word families without changing their object counts or animation data.

## Active archive mapping

Every address below is the **end** of its compressed stream. `inccru` in
`INC/MACROS.INC` places its label after `incbinfile`; relocation must retain
that convention.

| Source label | Active local CGX | End address | Decoded bytes | Raster text |
|---|---|---:|---:|---|
| `B0_CCR` | `B0_A` | `18f32d` | 16384 | RESULT/RANK; basic score; carriers destroyed; planets rescued; time/limit; Corneria damaged; partner continue; used/not used; total score; top-five heading and column labels; title/detail/erase/retry |
| `B1_CCR` | `B1_A` | `17ed60` | 8224 | SELECT PILOTS; E-CHARGE/SHIELD/SPEED. Pilot-name fragments are retained. |
| `B7_CCR` | `B7_A` | `198a70` | 8224 | Map PILOTS/SHIELD/ITEM/TIME/SCORE/CORNERIA DAMAGED |
| `B9_CCR` | `B9_A` | `198e8c` | 4096 | UP/DOWN/BOOST/SPECIAL/BRAKE/BLASTER and the alternate pieces used by controller layouts A–D |
| `B12_CCR` | `B12_A` | `18f875` | 4096 | Normal-controller warning and incompatible-console warning. Nintendo attribution is retained. |
| `E0_CCR` | `E0_A` | `179b60` | 16384 | Corneria fell; Arwing crashed; Andross destroyed; RECORD; expert-level unlock. Six pilot names are retained. |
| `E1_CCR` | `E1_A` | `18d4f1` | 8192 | Initial entry; select record; erase/confirmation/completion/empty-data messages; yes/no; PERFECT; TOTAL |
| `E3_CCR` | `E3_A` | `17e1c0` | 16384 | FIGHTER/MISSILE/HUNTER/VIRUS in both sizes; PAUSE; CARRIER/MOTHERSHIP. Destination names are retained. |
| `E4_CCR` | `E4_A` | `18903c` | 12288 | CONTROL SELECT; CONTROL; VIEW; WING MAN. A–D and 1P remain control identifiers. |
| `E9_CCR` | `E9_A_96` | `16fa9c` | 2048 | PUSH START. Nintendo copyright is retained. |
| `W0_CCR` | `W0_A` | `16d988` | 6144 | Small HUD ITEM/BLASTER/TARGET/SHIELD; private glyphs for READY, large TARGET, ENEMY GONE, CLEAR TIME, TOTAL TIME. Corneria is retained. |
| `W1_CCR` | `W1_A` | `16e168` | 6144 | Pause CONTINUE BATTLE / RETURN TO MAP / VIEW |

These are **not all one screen**. `B1/B3` are pilot selection; `B0/B6` are
result layers; `B2` is the records table; `B5` is initial entry/new high score.
The ordinary main menu and difficulty names use the 216 native message records.
The `CONFIG.ASM` sound/debug screen is gated by `enableconfig=0`, while the real
controller popup is built by `PSELECT.ASM`/`PSELECT2.ASM`.

## Screen and source references

| UI | Characters / maps / palette | Active source routines |
|---|---|---|
| Result | `B0_A`; `B0_A.scr` BG2 + `B6_A.scr` BG1; `B0.COL` | `TITLESUB.ASM` `Init_MRScreen_l`, `Set_MRBG1CGX`, `Set_MRBG1SCR`, `Set_MRBG2SCR`; `RESULT.ASM` |
| Records | `B0_A`; `B2_A.scr`; `B0.COL` | `TITLESUB.ASM` `Set_HSBG2CGX/SCR`; `BESTSCOR.ASM` |
| Initial entry | `B0_A` + `E1_A`; `B5_A.scr`; `B0.COL` | `TITLESUB.ASM` `Set_HIBG2SCR`; `NAMESET.ASM`, `BESTSCOR.ASM` |
| Pilot selection | `B1_A` + `E4_A`; `B1_A.scr/B3_A.scr`; `B1.COL` | `TITLE.ASM` `Set_MPBG1CGX/SCR`, `Set_MPBG2SCR`; `PSELECT.ASM` |
| Aircraft stats | `B1_A` tiles `b6..bf,d0,d1 / c6..cf,e0,e1` | `PSELECT.ASM` `amiset`, `itemdata1/2` |
| Controller popup | `B9_A`, **2bpp**; 13×6 tile draw tables | `PSELECT.ASM:1670` `CONFIG_A/B/C/D`; `PSELECT2.ASM` `disp_playerkeytype` |
| Mission map | `B7_A` at tile 0 + `B8_A` at tile 512; `B8_A.scr`; `B7.COL` | `MISMAP.ASM` `Set_MMBG2CGX/SCR`; sprites `E3_A` |
| Boot warnings | `B12_A`, **2bpp/mode 0**; `B12_A.scr/B13_A.scr`; `B0.COL` | `BOOTNMI.ASM` `Display_NOKmessage`, `Display_IllegalMessage`, `IllegalMessageCommon` |
| Title | `B16_A` background, 16×16 cells; `E9_A_96` start/copyright sprites | `BGS.ASM` `bg_title_1`; `SPRITES.ASM` `.title`; `OAMDATA.ASM` `obj_titlestart` |
| Game/pause HUD | `W0_A`; `W1_A` two 64-tile swap sets | `SPRITES.ASM` `.maingame`; `PAUSEMAP.ASM:403` `waku_data`, `viewmessage_data`; `IRQ.ASM` swap-buffer upload |

`B4_A` contains decorative 2bpp map/cloud pixels, not hidden UI wording.
`B14_A/B15_A` provide mission/continue framing. `E2/E5/E6/E7/E8` contain
portraits, aircraft, and effects. These banks were decoded during the sweep.

Japanese source branches use the unsuffixed resources. English uses `_A`.
PAL uses the English artwork except `B16_P` title branding. The E9 title sprite
has year variants 95/96/97/17; this candidate is guarded to the active 1996 ROM.

## Shared OAM alphabet audit

The large-letter assemblies cannot safely be translated by replacing one
arbitrary shared Latin glyph. Exact guarded data operands are included under
`shared_oam_audit` in the JSON, including each original table's full byte string,
sprite coordinates, character bytes, attribute bytes, and operand addresses.

| Table | Address | Small sprites | Caller / text |
|---|---:|---:|---|
| `OBJ_READY_R/E/A/D/Y` | `0bd39c`, `0bd3ad`, `0bd3be`, `0bd3cf`, `0bd3e0` | 4 each | `GAMEOBJ.ASM` `init_stageready`: READY animation |
| `OBJ_TARGET` | `0bd4ea` | 12 | `MISSOBJ.ASM` `Set_enemytargetOBJ`: large TARGET |
| `OBJ_ENEMYGONE` | `0bd14f` | 32 | `GAMEOBJ.ASM` `demo_enemygone`: ENEMY GONE |
| `OBJ_CLEARTIME` | `0bd815` | 18 | `GAMEOBJ.ASM` `disp_cleartotalobj`: CLEAR TIME |
| `OBJ_TOTALTIME` | `0bd85e` | 9 | `GAMEOBJ.ASM` `disp_cleartotalobj`: TOTAL TIME |

These assemblies are rewritten using a proven private subset of their old
component tiles. READY uses `Mmesobj` (`char+0x40`) with shared components and
palette changes between the top and bottom pieces. TARGET and ENEMY GONE also
reuse mirrored alphabet pieces. The **entire** component union is not private:
tiles `12/14/15/18/21/24` also form live 8×16 numerals. For example, TARGET's A-top
tile `12` is numeral six's vertically flipped lower half in `NDATA_6`, and
ENEMY GONE's tile `15` is numeral zero in `NDATA_0`. `SPRITES.ASM` `SetEnemyNumber`
calls `SPRSUB.ASM` `SetSprNumber_8x16_sub`, which reads these number tables.

The safe W0 pool is exactly `6b,6c,6d,70..7b,7d` (16 tiles). The generated audit
checks assembled small sprites and 16×16 sprite footprints against this pool,
as well as `NDATA`, `XDATA`, `WNUMBER_DATAH/L`, and `NUMBER_DATA` consumers.
The only equal-index objects outside these word families are record messages
using E1 and title-face objects using E6/E8; those archives are independent.
The old generic `GAMEMOJI` battle tables are absent in this `KBATTLE=0` build.
The source fixed HUD labels end at `67`, and W1 swaps the region `80..bf`, so
neither overlaps the selected pool. These bindings and exclusions are recorded
under `private_oam_pool_audit` in the JSON.

Each locale packs one fixed 8×8 Misaki cell per distinct letter, plus a blank.
Japanese, French, and Spanish use 16 tiles; German uses 12. OAM character and
local coordinate fields are remapped, with obsolete flips removed. Palette,
priority, size mode, and sprite counts are retained. The five separate READY
objects and their original sequence, velocity, and duration data are unchanged;
local offsets place the translated pieces at ordinary 8px spacing when their
source animations settle. Unused source sprites point to the transparent blank.

The resulting compact phrases are:

| Locale | READY / TARGET / ENEMY GONE / CLEAR TIME / TOTAL TIME |
|---|---|
| Japanese | じゅんび / 目標 / 全滅 / クリア時間 / 合計時間 |
| German | BEREIT / ZIEL / GEGNER WEG / ZEIT / GESAMT |
| French | PRET / CIBLE / ENNEMI VAINCU / TEMPS / TOTAL |
| Spanish | LISTO / BLANCO / ENEMIGO VENCIDO / TIEMPO / TOTAL |

The apparently empty `W0` tiles `50..57` are the upper halves of 16×16 HUD
sprites referenced by `SPRDATA.ASM` and are not safe free storage. W1's apparent
TAL/ME fragments are TOTAL/TIME letter pieces, not a TALK/HELP prompt.
Likewise, the large ENEMY-looking W0 atlas fragment is component alphabet
geometry: tiles `6b/6c` also form the large TARGET's R. It is excluded from
direct rectangle replacement and handled only by the guarded word remap.
With `_obj_cgx=6400` and the PPU
object base `6000`, these OAM character indices correspond to W0 source tiles
after subtracting `40h`.

Appending W0 after its 192 source tiles is **not safe in the current main-game
VRAM layout**. `_obj_cgx=6400` words places W0 at byte `c800`; its existing
6144-byte upload ends at byte `e000`. `VARS.INC:339` defines `_bg2_cgx=7000`
words (byte `e000`), and `bg2_cgx_len=8*k` uses `e000..ffff` for BG2 characters.
`SCREEN.ASM` main-game layout setters install both addresses. Thus proposed
appended raw indices 192–447 would alias active BG2 graphics even though they
fit the nine-bit object character index. This append route was rejected before
changing any decoded sizes, DMA lengths, OAM tables, or generated patches.

## Reproduction and checks

```powershell
python tools/check_starfox2_artwork.py
python tools/check_starfox2_artwork.py --language japanese
python tools/check_starfox2_artwork.py --generate-localization
```

The default diagnostic produced 16 map/draw-table previews and verified 33
compressed streams byte-for-byte against the active ROM. All configured map
previews resolve every tile. Generation rejects missing glyphs, over-width
labels, conflicting shared-pixel edits, unexpected ROM CRCs, archive mismatches,
changed decoded sizes, and invalid/overlapping byte runs. Each emitted delta set
is reapplied to its original input and compared with the generated pixels.

The payload is about 15–16 KiB per locale, spread over 12 guarded archives, plus
nine small OAM table replacements. The generator uses existing text cells and
the audited 16-cell private pool; it allocates no additional tile slots and does
not increase source DMA lengths. `output_size` equals original `decoded_size`
for every generated archive. Runtime relocation can expand the
compressed streams in verified all-FF ROM padding. W1 requires the exact delayed
8-bit-bank operand sequence emitted by `km_decrunchcgx`, in addition to the
contiguous 14-byte `decvramnotrans` pattern used by most UI archives.

Selected previews and receipts are under
`build/validation/active/sf2-artwork/` (approximately 9 MiB):

- `english-contact.png`: decoded source maps and character atlases.
- `localized-contact.png`: result, records, and warning screens in four locales.
- `localized-<locale>-CONFIG_A/B/C/D.png`: actual controller draw-table layouts.
- `localized-<locale>-mission-map-panel.png`: translated map HUD in source colors.
- `localized-<locale>-labels.png`: every translated label at native font size.
- `localized-<locale>-oam-words.png`: the five remapped word families; READY is
  shown at the settled centers derived from its unchanged source constants.
- `localized-<locale>-<asset>-atlas.png`: source-cell geometry, including names
  and artwork outside each changed rectangle.

The scratch set remains on C:, below the 1 GiB project limit; the final check
retained more than 77 GiB free. No external assets, full snapshots, extra builds,
worktrees, or cartridge copies were created. The generated C++20 header also
passes a standalone `g++ -std=c++20 -fsyntax-only` check.
