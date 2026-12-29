# SF2 playtest follow-up

These checks include observations made during motion and scene changes.
Keep the same save, display size, renderer and controls for comparisons.
Test standard, widescreen and ultrawide views. Compare the original central
area at the same source tick, then inspect both margins at intermediate
frames. A stable FPS counter alone does not establish smooth animation.

## Replay and rendering checks

| Scene | What to check | Evidence and remaining work |
| --- | --- | --- |
| Blaster | Sweep a bright beam behind the old bar and charge the weapon during radio messages. | The presentation and compositor tests cover the three source footprints ending at x=239. The left edge is x=198 for Peppy/Slippy, 208 for Fox/Falco and 223 for Miyu/Fay. Check active charging and custom layouts. |
| Moving HUD | Turn quickly while the green triangles cross the screen, switch TARGET to LOCKED and deplete a boss bar. | Tests cover paired stroke motion, glyph changes and shaded health fill down to zero and back. Check the markers against live enemy motion. |
| Briefing | Watch the target monitor appear and disappear. | A 16:9 sample has clean side margins. Check the frames before and after it. |
| Credits | Check names, role text, fades, stars and whole ships at both masks. | Fixed a ten-line sky mismatch above the models. With historical audio timing, 50 sampled frames matched native text regions and showed no wing leakage. Restricting the brightness check to the model clip let all 480 sampled model frames pass resident composition preparation, up from zero. Current-driver victory and GPU pacing still need separate checks. |
| Intro | Follow logo lava, final letter movement and fly-away, both intro backgrounds, radio boxes, ship colours, beams, exhaust and close passes. | The clipped FIERYFONT_C pass now restores its native fire ink while the dark letters rotate. The live test checks the left-only stage and progression to the right. Check every camera cut for missing faces, stale top pixels and lighting changes with ray tracing on and off. |
| Map and battleships | Check map scrolling, the entrance camera, flyover walls, doors, pause map and victory close-up. | KABE_TO2 through KABE_TO6 now use the room-wall interpolation rules. The right-side gap seen after slice 10680 is closed in two sampled 16:9 views. Check other angles and the pause overlay. |
| Space | Follow small sprites, large asteroids, stars, debris and the background through a sustained turn and reversal. | A scaled MDUST sprite now moves independently of an unknown sibling when every opaque span matches native ink. Tests cover 1×, 2× and a one-pixel mismatch. Check camera-relative drift, segmented edges, independent side motion and disappearing Pigma explosions in live scenes. |
| Transitions | Trigger damage flashes, expanding circles and stripe wipes with rocks and models crossing each edge. | Check that masks cover the complete scene after geometry. Preserve the intended stripes. |
| Titania | Repeat pause and resume around the slowdown. Watch audio, frame times and memory before, during and after pause. | Also inspect the rising base and tree, Moai shadow, flickering duplicates below fire pillars and stray victory particles. |
| Venom | Enter with a rock at the right edge. Walk across the textured roof and rotate near walls. | Mixed-owner dust tests now verify independent point motion while retaining unrecognized sibling pixels at 1× and 2×. Check wipe ordering, ground debris cadence, wall continuity and texture distortion against the source. |
| Astropolis | Compare camera cuts and lava movement. | The tester confirmed heat haze is present. Preserve it and check the background jump separately. |
| Andross | Check cube explosion pacing, tunnel, split mask, white top border and both music and effects through the final phase. | The current driver produced non-silent PCM in 81 consecutive windows leading up to defeat and all 21 windows sampled at initials entry. Each window spans 60 source slices. This does not distinguish music from effects. Compare mask halves against source frames during separation. |
| Game Over | Watch letters fly off the left edge, the expanded backdrop, portrait and continue prompt. | A 400×224 Windows replay from slice 35515 showed moving letters, portrait and prompt. Recheck ultrawide edges and the alternate defeat routes. |
| Timing | Compare Accurate mode game time, Tab, speed modifiers and high-refresh motion against source timing. | Include the map, pause, credits and initials screen. Look for the reported 10–36 FPS runs and intermittent 40–50 FPS drops during play. |

## Headless replay baseline

### Follow-up checks on Windows x64

The compositor suite exercises quarter-pixel scenery motion at 4× on
both background planes in modes 1 and 2, including BG3 vertical offsets,
camera cuts and fixed bitmap artwork. Native scale, mosaic and 16×16
tiles keep the original sampling. This test does not establish the
Astropolis camera cuts or Meteor turns are visually smooth.

With MSAA and resident composition primed during loading, the 800×448
offscreen run from slice 946 produced 240 resident batches, 234 intermediate
poses and zero replays on each backend. D3D12 took 4.000 seconds with
13 frames over 20 ms and a 30.53 ms worst frame. Vulkan took 4.001
seconds with four over 20 ms and a 21.56 ms worst frame. These timings
include pacing and exclude loading. Ray tracing was off. The separate
112-frame flash checks gave 110 TAA resolves and 82 MSAA window resolves.
The results apply to the intro, not to textured bombs in battle.

### Projected effects

The host now takes the signed high word of the full GSU projection product.
Previously a 16-bit conversion restricted offsets to −1 and 0. The live
presentation test checks intro particle ink on both sides of the vanishing
point and requires movement at a fractional pose. A controller replay through
slice 11480 checked 2,106 surviving particle pixels across 110 particle frames
against projected dots in draw order, with zero mismatches. This checks final
source ink, not the timing of every intermediate pose. A separate mixed-owner
test crosses the original viewport edges at 1×, 2× and 3×, preserving an
unknown sibling even when part of the moving sprite has no source pixels.

At slice 1247 the source reported 64 dust slots and no MPART particles.
The off-centre explosion was visible without the stray bright centre cluster
in both the software and GPU captures. A separate check through slice 11899
found no near-centre collapses among 35,250 intro and 28,752 gameplay
samples. It checked projected dots at depths 256–12288 against the
camera-space projection, excluding lines, empty slots and unprojected points.

### Vertical scroll

Mode 2 can keep Y scroll at zero while BG3 changes the vertical offset of
each scenery column. The compositor interpolates these offsets during the
same interval as the camera, independently of bitmap and HUD fetches.
Tests cover both plane assignments, wraparound and a camera cut. A paced
2× Windows replay from slice 5880 presented 180 frames in three seconds
with 170 intermediate poses and all 180 batches resident. Integer source
pixels still limit motion smaller than one logical pixel.

### Windows renderer checks

Run `python -B tools/check_starfox2_renderers.py PATH_TO_EXE PATH_TO_TEST_PREGAME_CFG`
from the workspace with local assets and Pillow installed. The test uses
temporary settings under the active validation directory. It runs Software
once, then GPU Accurate, GPU Fast and Modern with Auto, Vulkan, Direct3D 12
and Direct3D 11. Use `--slice 1429` for the intro. The default battle starts
at 10680. The 64 unpaced slices check deterministic output and shutdown.
Use paced runs separately for interpolation and latency.

Modern uses SF2's GPU Fast path. Direct3D 11 presents CPU geometry through
SDL. Auto selected Vulkan on the tested laptop. Compare images within each
path, since presenter filtering and effects can change pixel values across
paths. Always check the process exit code after the last frame. A stale
SourceModels object in a local incremental build crashed on Modern teardown
even after the host printed a successful frame summary.
At slice 946, explicitly linking the current SourceModels object ahead
of the cached archives cleared the Modern exit fault on all four backend
selections. All 13 mode/backend combinations passed the 64-frame replay
and exited cleanly on that link. Refresh both copies of SourceModels and
the Modern archive when building from an older cache.

At battle slice 10680 the radar uses OBJ half-add with the bitmap on the
subscreen. When the GPU owns that bitmap, the resident compositor now sends
the radar colour as the fixed operand over geometry. At 1× with bloom and
filtering disabled the Vulkan Fast and D3D12 Accurate samples matched.
The D3D11 sample differed only inside the radar (maximum channel difference
17). This path requires the same native-pixel descriptors as fixed flashes.
Temporal reconstruction, motion blur and multisampled colour are excluded.

### Frame pacing

At campaign slice 15232, a 480-frame Windows run at 400×224, 2× scale,
60 FPS target and resident GPU shadows took 8.183 seconds. It produced
455 intermediate poses. All 480 model batches stayed resident with zero
recovery events or GPU replays. Nine frames exceeded 20 ms including
pacing. The first frame spent 117 ms in model submission. Check startup
separately from sustained turns and from the Titania pause report.
The effect batching test verifies that a skipped shape does not split
adjacent particle draws, while a visible shape preserves painter order.

After warming both model slots and a sustained run of in-place draws,
the same 480-frame replay took 8.000 seconds with 453 intermediate poses,
480 resident batches and no GPU recoveries or replays. First submission
took 28 ms. There were 23 frames over 20 ms including pacing, so this
does not establish a sustained pacing improvement. The extra loading
sequence initially ran only at raster sizes of at most 1,048,576 pixels.

The loading pass now budgets up to eight extra draw pairs within a
16,777,216-pixel workload. At 400×224 and 4× scale this warms five pairs.
Starting at slice 10680 with resident shadows, first model submission
took 58 ms before and 15, 23 and 18 ms in three updated runs. All 1,080
updated model batches stayed resident without GPU replay. Frame pacing
varied across runs. In the last 300-frame trace, 37 frames exceeded
20 ms and 13 exceeded 16.67 ms after subtracting measured pacing.
The first frame still spent 43 ms in presentation with no pacing wait.

After adding native instruction variants, one 768-slice controller
branch for each of nine distinct first-failure addresses passed on
incremental builds. Recheck all affected branches on the final build.
Battle 4, rotation 6, offsets 3072 and 4608 also passed 768 slices each
in native-only mode after adding 89 Super FX variants. After resolving
SH_SHADOW and the remaining KABE_TO walls, rejected draws fell from
179 to 28 and from 198 to 34 respectively. These counts include
occluded models, so they are not counts of visible defects.
After discounting pixels hidden by later owners and the transparent
half of a stippled shadow, the same two branches recorded 26 and 21
rejections. Regression checks reject earlier and ambiguous owners as
evidence of occlusion.

Battle 6, rotation 4, offset 0 passed 768 native-only slices. Of 271
rejections, 190 were distant MDUST slots with scale −1 and no surviving
ink. Skipping those empty slots allows endpoint validation to be reused.
One M_IWA_1 rock with its pivot behind the eye matched the exact remaining
edge pixel. Of the 80 remaining rejections, 78 had no surviving source
ink. ARROW_0 and KAIFUKU had mismatches and retain the original pixels.
This does not verify their widescreen margins.

At slice 25854 the updated 400×224, 2× Windows replay delivered 480 frames
in 8.002 seconds with 423 intermediate poses, 480 resident model batches
and no GPU replays. Eleven frames exceeded 20 ms including pacing, down
from 17 in the previous sample. Both runs had a long first frame.

## Intro flash regression

Run `tools/check_starfox2_renderers.py EXE CONFIG --temporal-flash` on
Windows with D3D12. The unpaced replay starts at slice 946 and advances
112 slices through two colour windows. At 400×224 and 2× scale the old
path kept 30 batches resident with 27 TAA resolves. Passing the original
screen-space colour descriptors to the temporal world pass kept all 112
resident with 110 resolves. At slice 1018, native, TAA and FSR1
(616×345 to 800×448) showed the same circular flash over the beams.
These are residency checks, not paced performance measurements.

Use `--msaa-flash` for 4× MSAA. The D3D12 replay resolved all 82
colour-window frames from retained samples and kept 112/112 batches
resident. In the shorter 72-slice replay ending at 1018, residency went
from 23/72 to 72/72. The D3D12 and Vulkan previews downsampled to
400×224 matched pixel for pixel.

With pacing enabled, both drivers presented 240 frames in 4.000 seconds
from slice 946 with 240 resident batches and no model replays. Including
pacing, D3D12 had four frames over 20 ms (91 ms first frame) and Vulkan
had 32 (41 ms worst frame). Both runs used hidden GPU presentation,
dummy audio and no ray tracing. Frame pacing still needs attention.

## Map to battle transition

Start at campaign slice 5230 for 180 frames. Compare model submission
at slices 5276 and 5303, including first use of the 68-face ship.
In two traced 2× Windows GPU Accurate runs, expanding the loading mesh
to 72 faces and including a texture reduced these submission times from
53 and 57 ms to 26 and 12 ms. The 3× GPU Fast check measured 33 and
21 ms. Each run kept all 133 model batches resident. The first 47
map frames have no model submission. They still use the GPU effects
pass, whose trace count alone does not indicate model readbacks.

The shadow pass interpolates flattened matrices and records source-scale
spans on the CPU. GPU and software rasterization use the same transparent
checkerboard. Tests verify the pattern at 1×, 2× and 3×. At slice 10680,
the 2× Windows run presented 480 frames in 8.000 seconds with 479
intermediate poses and 480 resident batches. Nine frames exceeded 20 ms
including pacing. No GPU recoveries or replays were logged.

The fade at slices 35523–35544 uses the fixed-colour descriptor's
brightness field after the five-bit blend. A compositor regression tests
level 13 against software. In the following Game Over scene, a valid
layered model job now replaces the central bitmap as well as drawing in
the margins. In two paced 540-frame runs starting at 35515 with the fade
change, 31 of 448 model batches stayed resident before the Game Over
change and 455 of 455 afterward. The runs ended nine source slices apart,
so the samples compare residency, not identical animation poses.

## Late battle shadow check

For battle 13, rotation 0, offset 1536, a native-only replay of 768 slices
passed the earlier stop at $069E97. All eight directions ran for 96 slices
each. Of 224 rendered samples, the probe counted 3707 accepted records
and 11 rejected records. Tracing the latter showed nine A_WING and two
A_WING_1 shadow passes with no surviving owner pixels in the source
bitmap. Their projected bounds were within x=48–144 and y=161–191 on
the 224×192 native raster. Other owners occupied every projected pixel.
These samples give no reason to override the shadow visibility check.

The transformation replay at the same offset exercises both directions
of the flight/walker handoff. Only adjacent source shapes in the same
A, B or C family share pose history for a given object and pass. At
generation 13012 the live A_WING_0 to A_WING_1 step moved from x=-2 to
x=-3. At half phase both the ship and its shadow rendered at x=-2.5.
The source mesh still changes on the source tick. The presentation tests
also reject a family change and a skipped transformation stage.

Use the [encounter matrix](STARFOX2.md#headless-encounter-stress) for
directional and script coverage. It cannot confirm visual quality, audio
device continuity or frame pacing on a player's GPU.
