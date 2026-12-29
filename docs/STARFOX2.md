# Star Fox 2 integration

Star Fox 2 uses a separate, user-generated `Starfox2-Assets.BIN`. The existing
`Starfox-Assets.BIN` continues to supply Original and EX. Release packages must
contain neither asset file nor a retail ROM.

## Creating assets

The standalone builder accepts a game option.

```sh
starfox_asset_builder --starfox2 "Star Fox 2 (USA, Europe).sfc"
```

This creates `Starfox2-Assets.BIN`. An optional final argument specifies the
output path. On Windows, dropping a ROM onto `BUILD-ASSETS.bat` displays a choice
between Star Fox / Starwing and Star Fox 2.

Supported SF2 inputs are the unmodified retail USA/Europe and Japanese Classic
Mini / Switch Online images. A 512-byte copier header is accepted. Archives,
prototypes, modified ROMs and Star Fox 1 are rejected by content checks.

The builder applies the embedded source patch and includes the corresponding
source symbols in the companion. Japanese retail inputs are first converted to
the common USA/Europe retail base. Both inputs produce the same source-built
game. The file is bound to the executable's source-resource manifest, so an
incompatible old companion is rejected instead of mixing code and symbols.
Earlier development companions containing only the retail cartridge are
upgraded when imported again.

## Setup

On first boot, the required Original/EX import runs first. The next prompt offers
the Star Fox 2 import. Canceling the second prompt leaves SF2 available for a
later import through the experience selector. Selecting unavailable SF2 and
pressing Enter opens its file picker again. Installed SF2 companions are
validated before use and stored beside the existing companion in app storage.

SF2 reuses all six existing language choices. Native messages, fonts, HUD and
menu artwork are documented in [STARFOX2-LOCALIZATION.md](STARFOX2-LOCALIZATION.md).

## Playing

Select Star Fox 2 in the real Enhanced pre-game menu and choose Start. Escape,
F1, the controller Guide button or Android Back returns to that menu. Choose
Resume to continue the same SF2 session. Source Start remains the cartridge's
pause/menu key. Changing language requires confirmation before restarting SF2;
switching to Original or EX ends the live SF2 session.

The source battery save is stored separately as `starfox2-save.bin`. It is
written periodically and when returning to the menu or exiting. Reset restarts
the source game while preserving that battery save. Host save-state shortcuts
are unavailable for SF2 because the source GSU state is not serialized.

Keyboard, controller remapping, a second controller, the existing touch layout,
fullscreen and the shared presentation/post-processing path are reused. SF2's
native 256 by 224 screen anchors the HUD and text within the selected display
width. The Original/EX HUD editor does not edit that layout. Configure
the shared touch-button layout from Original or EX. The native SPC driver mixes
music and sound effects together, so SF2 exposes a single Game Volume control.
The Original/EX separate volume controls retain their existing behavior.

## Source development

The pinned `upstream-ultrastarfox2` submodule contains the source. Its audio files
are supplied locally from the developer's USA/Europe ROM. The extraction layout
stores offsets, lengths and Git blob hashes and verifies every block before
writing anything. It never replaces different local source assets.

```powershell
powershell -NoProfile -File tools/build_starfox2_source.ps1 -RetailRom "C:/path/to/Star Fox 2 (USA, Europe).sfc"
```

The assembler produces `SF2.SFC` and `SYMBOLS.TXT` in the submodule. Build logs
use the single scratch directory `build/validation/active`. These local game
assets must never be committed or attached to source-only CI.

To regenerate the public source delta and symbols after changing the pinned
source build, use the two local retail cartridges and its assembler outputs:

```powershell
python tools/generate_starfox2_resources.py --retail "C:/path/to/Star Fox 2 (USA, Europe).sfc" --japan "C:/path/to/Star Fox 2 (Japan) (Classic Mini, Switch Online).sfc" --source upstream-ultrastarfox2/SF2.SFC --symbols upstream-ultrastarfox2/SYMBOLS.TXT --output-root .
```

This writes BPS deltas, the symbol map and a small provenance receipt. It never
copies a cartridge to the public resource directories. The generator also checks
that all 62 unchanged sound blocks are referenced from the user's cartridge
rather than duplicated as literal payloads in the source patch.

## Current state

The asset builder, first-run import and flat SDL host handoff are implemented.
SF2 runs its own source campaign, CPU/GSU work and SPC audio through the shared
Enhanced adapters. The existing background/sprite renderers compose native
PPU layers, windows, color math and completed-frame brightness before the
existing window presents them. Source work yields on a logical NTSC raster;
audio and host pacing use the elapsed source cycles rather than counting each
GSU transfer as a game tick.

The SF2 adapter records completed GSU draw jobs. It resolves each model's
active level of detail and depth colours and projects it with the game's
128-unit focal length. The shared renderer can interpolate matching poses
between completed jobs at the selected presentation rate. It never advances
the campaign or SPC clock to generate intermediate frames. Widescreen
recovers horizontal rejections from the draw list and the transformed
mesh pass. The latter also retains the selected shadow geometry. Objects
removed before draw-list submission remain unavailable, as do shadows
rejected before the cartridge selects their geometry.

Gameplay keeps the source background and HUD. The native center is also
retained for menus, cutscenes and active radio messages. Models that cannot
be matched to their native silhouette retain their visible cartridge pixels.
These fallback pixels have no additional geometry for interpolation or ray
tracing. Supported model geometry supplies the shared shadow and reflection
paths. The headless tests exercise software shadows, not hardware RT.

Automated checks cover actual source title, difficulty, pilot selection,
mission map/briefings and entry into a battle with steering and firing. The
briefing's VRAM matches the local reference emulator byte for byte. Tests also
cover battery-save validation, source audio timing, full GSU execution, native
composition, all localized text/artwork, capability-gated front-end selection
and Original shared-core regressions. Headless SDL checks exercise start and
resume through the actual pre-game host without changing user settings.

Eligible SF2 GPU sessions prepare model pipelines during the `RENDERING...`
loading screen before starting the presentation clock. This avoids doing the
first model pipeline setup during the intro. Both persistent model slots are
also warmed with a bounded allocation envelope before the synthetic output is
cleared and GPU work completes. Idle menus and disabled previews
do not perform this preparation; unsupported GPU preparation falls back to
the existing rendering path. The source simulation and audio cadence remain
unchanged.

## Campaign regression

The 65816 and Super FX adapters now include ahead-of-time C++ source blocks.
The owned decoder remains available for diagnostics and source paths not yet
proved by the source inventory. It is not used by the checked SF2 startup or
default campaign: the startup-inclusive `--require-native` campaign check
selects `ExecutionPolicy::NativeOnly` before initialization. An unknown PC,
opcode mismatch or unsupported CPU mode stops execution instead of dispatching
through the decoder. GSU rejection occurs before prefetch or observer callbacks.
Host bootstrap
instructions, interrupt entries and source instructions have separate counters.
The equivalent SF1/EX startup, intro and opening-gameplay checks also report
zero generic source instructions. These receipts establish coverage of those
paths; unvisited indirect targets and emulation-mode transitions still require
source-coverage review before removing the decoder entirely.

To enforce the SF2 execution check, run `starfox2_campaign_check` with the source
cartridge, symbol map and campaign fixture paths followed by `--require-native`.
Execution diagnostics are optional and disabled during ordinary play.
`starfox_classic_native_check ROM SYMBOLS` checks startup, intro and opening
gameplay for a caller-supplied SF1 or EX source pair. Add `--maps-only 60` to
audit the supported level-entry catalog for 60 source ticks per entry. These
tools write no cartridge copies or audio files.
For the longer gameplay audit, use `--maps-only 2000 --exercise-controls`.
The repeatable control schedule holds fire, alternates steering and exercises
boost, brake, shoulder rolls and bombs; `--help` describes its exact timing.

`tools/audit_65816_listing.py` checks assembler-derived ROM instruction
metadata against its source cartridge and the generated C++ entries. Only
exact instruction spans with matching SHA256 hashes qualify by default.
The optional `--opcode-guarded-candidates` mode also exports classified spans
whose opcode matches but whose operands or length differ. Those candidates
retain live operands and a fetched-opcode guard; they do not prove source
instruction boundaries or reachability. Exact and opcode-only provenance stay
separate. All four M/X states remain independently guarded at execution;
assembler width declarations do not establish runtime width. The audit keeps
unexpanded macros, differing spans and other banks outside its coverage and
does not claim whole-program closure from a visible instruction subset.

`starfox2_campaign` starts a fresh English session and replays
[controller input](../tests/fixtures/starfox2-campaign.txt) on the default
difficulty (Normal on screen, difficulty byte 0). It exercises both occupied
planets, both battleships, the loss of one pilot and continuation with the
partner, the final base and Andross. The replay reaches the credits at source
slice 86,468. It presses Start after allowing the credits to run and checks
the victory result (mode 8, result 2) at slice 101,554. Slice numbers are
zero-based source boundaries, independent of display FPS. This test uses
no checkpoint, save file or game-state edits.

Run `ctest -R '^starfox2_campaign$' --output-on-failure` from a configured
build with the private source cartridge and symbols available. The fixture
contains only decimal run lengths and hexadecimal controller masks.

SF2 retains the original sky and ground. The six environment controls remain
available in Original and EX. The [translation review](STARFOX2-TRANSLATION-REVIEW.md)
covers the scripts and native text layout. Other difficulties, alternate
routes, every localized scene and independent fluent-speaker acceptance
remain outside this playthrough.
VR and console front ends keep SF2 disabled until they have an explicit host
implementation.

## Headless encounter stress

Build `starfox2_encounter_check` with local SF2 test inputs. Run
`ctest -R '^starfox2_encounter_' --output-on-failure` for two native-only
smoke tests. The second uses an alternate difficulty controller prefix.

Run `python -B tools/stress_starfox2.py PATH_TO_CHECKER` for the long matrix.
It replays the campaign from a clean battery, discovers controllable battles
and restarts from the same inputs for each branch. Each 768-slice sweep
cycles through eight directions with fire, boost, brake, special and
transformation inputs. The full matrix rotates the starting direction eight
ways and samples later parts of each encounter at 768-slice intervals.
This can take hours. Configure `STARFOX2_FULL_STRESS=ON` to opt into CTest.

Use `--rotations 1 --stride 0` for one sweep per encounter or
`--battle 4 --offset 768 --rotations 1` to repeat a specific branch.
Repeat `--replay FILE` for additional campaign routes. JSON goes to stdout
and progress to stderr. Exit 1 indicates a failed run. Exit 2 indicates
partial coverage, including targeted runs. The victory check remains
mandatory on full campaigns even when the input transcript runs out.

Use `--progress build/validation/active/sf2-matrix.jsonl` to record each
run in a fresh file. After a fix, pass that file to `--retry` to repeat
the failed branches with the same battle, starting offset and rotation.
Use the original `--duration` if it differed from 768. For custom routes,
specify the same `--replay` files. Only complete records are read. Duplicate
failures are run once. This is a targeted test and does not rerun or certify
the campaign. A clean retry returns 2 for partial coverage.

The report separates physical input from actor headings and 8-by-8 world
cells. Cells cover the signed coordinate range, including inaccessible
locations. Map and behavior entries count only when their command addresses
are fetched. The static inventory includes helpers, weapons and alternate
branches. It cannot prove that every enemy instance was fought. Section
fetches show script execution, not physical exploration. Timing measures
CPU simulation and headless composition. Rejected models may use native
artwork and need visual inspection. No GPU presentation or sound device is
used, and the checker writes no screenshots, game assets or saves.
