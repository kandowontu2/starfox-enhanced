# SF2 screenshot review

These are observations from the supplied captures and accompanying playtest
notes. A still can show a discontinuity or an FPS reading. It cannot establish
frame pacing, the order of draws or whether an object was ever submitted.
Rows remain open unless the specific scene has been checked.

## Credits and returning fleet

| Scene | Observation | Check |
| --- | --- | --- |
| Cannon Betrayer | Rear ends abruptly inside the visible picture. | Count hull sections before and after projection while it crosses both old edges. Check whether each section still has faces in the wide frame. |
| Mirage Dragon | A vertical break crosses the close-up. Separated segments can also be seen in the wider view. | Follow the same joints through both edges. Compare the full pose with the native bitmap overlay disabled and enabled. |
| Hal Bird | Thin lines and filled faces appear offset. | Compare line endpoints and polygon vertices at the same interpolation fraction. |
| Moth Glider, Planet Missile, Night Fang | Models look coarse, stretched or jittery even with high FPS readings. | Compare center and side resolution at 1× and higher scales. Check for frames that restore source pixels. |
| Credits titles and masks | Earlier captures show missing text and models over black bands at 19–23 FPS. Later captures show readable names and roles. | Preserve text fades and intentional credits bands. Check all rows during transitions as well as steady shots. |
| Return to mothership | Arwings reportedly flicker beyond the old playfield. | Track each craft across consecutive frames independently of credits masking. |

## Campaign and intro

| Area | Observation and follow-up |
| --- | --- |
| Startup | The logo fire should sweep from left to right. Check the last frames for stepping, the intro ship for color and edge loss, and opening dialogue for missing boxes. |
| Persistent particles | A small bright source near center was reported in the intro, gameplay and possibly Titania victory. Trace the emitter across scene changes. Compare stars, debris and exhaust movement across both edges. |
| Explosions and flashes | The circular flash has rectangular side bands and a clipped arc. Check it separately from the textured Meteor bomb, Pigma's left-edge explosion and full-width red damage flash. |
| Camera motion | Compare vertical scroll and turns against models, small asteroid sprites and ground debris. Check large asteroid segmentation and Astropolis camera cuts separately. |
| Targeting and weapons | Check the TARGET label, green guides, twin plasma shots, lasers and explosions between simulation ticks. Compare idle and sustained fire in the same tunnel. |
| HUD | Check the detached blaster fill, altitude gauge placement at 16:9, boss health depletion and geometry around opening and closing radio boxes. |
| Map and briefings | Map reported at 36 FPS. Briefing shows unrelated tiles in both margins. Check the transition back to gameplay too. |
| Bases and battleships | Missing side walls at doors and after the core fight, flyover clipping, stray tiles as the door closes, and close-up victory artifacts. Distinguish absent source geometry from discarded faces. |
| Titania | FPS reportedly fell to 10–14 with audio skips and recovered after unpausing. Check frame times before, during and after pause. Inspect below-ground portions of rising trees and bases, dark Moai geometry and intermittent fire-pillar duplicates. |
| Venom and tunnels | Examine texture warping on roofs, walls and tunnel panels. A rock reportedly drew over the stripe fade. The stripe pattern itself was later accepted. |
| Meteor and Eladard | Compare Queen Dragon before and after defeat, including background turns. Eladard had a performance complaint without a specific visual defect. |
| Astropolis and Andross | Check lava, cube explosion and tunnel pacing, mask separation and recurring top scanline. Tester confirmed heatwave was present. Later Andross audio worked and the mask looked better. |
| Ending and scores | Audio reportedly returned in the ending, stopped at initials, then resumed at title. Check music and effects independently through the entire sequence. |
| Game Over | Inspect departing letters on the left and the quality of the expanded background. Keep the portrait and prompt intact. |

## Capture index

Each ID is the first group in the supplied clipboard filename. Multiple
reports in the same image are listed together. A later clarification leaves
the original symptom in the regression list.

| Capture | Checks |
| --- | --- |
| 8005d53e | Logo breakup, model lighting going black |
| b5d7c2c6, 46e5f0fe, 1f05c883 | Top line, intro carrier clipping, wrong colors and flicker |
| 582a940b, 3a6a1b6c | Battle seam and central red flash |
| 1b34f7bb | Center-channel phase in stereo, separate from the later audio dropouts |
| dfdaef70, 79675c3c, 688c9a7e | Circular explosion cropped, extended bands and squared edges |
| 0a4bdf14, 6824e560, 83c6d48f | Flying letters clipped, lava wipe direction, missing dialogue, intro culling. Corneria tile reference requested separately |
| 9e017e3b | Laser and exhaust movement |
| bc6f531e, 6a8694ea, c33c4306 | Asteroid movement relative to camera, Accurate speed, departing Game Over letters |
| 0e6c172f | Background scroll, asteroid cadence and Pigma explosion clipped left |
| 3c5494ee | Map movement and briefing side garbage |
| ceba4434, 7687f8ee | Missing room wall while paused and battleship flyover clipping |
| 9dbc2428, c278f08d | Detached dark gauge and residual marks crossing geometry |
| 94f38582 | Walls, blaster bar, briefing sides, camera movement, entrance |
| 53e14d30 | Door tiles, close-up victory ship, transition stripes later clarified |
| d90f7946, 0df67298, c5c69295 | Titania pause slowdown, audio breakup, recovery and recurring dips |
| 82cf5bf4, 325e3a71, 295861e6 | Rising base and tree, Moai shadow, fire-pillar doubles |
| 5e646cde, fb84b9a9, d5975d8b, 22742cb8 | Stray emitter in victory, intro and gameplay |
| 4cca3cb5, c943cf71 | Rock above stripe fade, ground debris cadence |
| d691da77, 959d3787, a93c83d5 | Roof textures, grazing wall view and orange wedge near base |
| 355bc62c, bfea31e7 | Large asteroid segmentation, Astropolis camera cut, lava and later heatwave confirmation |
| 1fac1acd, b5f3718a, 20e3ef1b | Cube blast, tunnel, lost audio, split mask and top scanline |
| 32c90967, 80611462 | Ending sound recovery and gameplay bars |
| 9ce8c53e, ee80f760, d6f5db1d | Credit text, masking and cadence, initials audio loss and title recovery |
| 78066ee4, 7b1cae17, 60feb283 | Vertical jitter, target and guides, bomb clipping, Queen Dragon, texture warping |
| 85d999cf, 707b80d0, ac37f023 | Door sides, depleting HP, radio distortion, core room walls |
| f3192b69 | Entrance walls, plasma movement, Eladard, Astropolis camera cut |
| fef5ce61 | Altitude position, firing, tunnel textures, Andross retest, returning fleet and credits |
| f913e75b, 350a4135 | Low-resolution credits, jitter and Hal Bird line alignment |
| 0bed1bd8, eb2f3bf2 | Cannon Betrayer stern and Mirage Dragon vertical discontinuity |

## Verification limits

### Final battle and initials

The previous controller recording diverged at slice 69885 after the late
sound bank change. At 73586 it steered away from a live Andross mask.
Holding that direction longer did not win. Releasing the approach turn
four slices earlier and extending the firing sequence reached credits at
86468 and the victory result at 101554 with the corrected audio entry.
The replay changes controller input only.

The long test `starfox2_initials_audio` holds the approach input for
five extra slices relative to the new approach and reaches the last pilot loss at 73932, results at
74307 and initials at 81069. It passed with audio above the threshold on
1185 of 1200 slices and zero generic CPU instructions, CPU opcode
mismatches or generic Super FX instructions. A second native-only
controller route reached initials at 83708 and continued to 96000.
Neither showed 120 consecutive silent slices during initials. This checks
the mixed signal before device playback. Independent music and effects
during victory and the return to the title still need listening checks.

### Credits

The compositor regression passed for stale bitmap artwork in the credits
model area. The 94,000-slice replay did not exercise the credits check after
slice 71,000. It reached mode 8. A separate test entered the source ending
demo directly at JUMP_DEMO with KW_DEMONUMBER set to 28. All 4,921 sampled
credits generations accepted their submitted packets. Software frames at
4,320 and 5,160 show the hull and dragon crossing the former boundary.
This does not verify the complete campaign or the presence of every expected
part before capture.

For focused retests use an isolated test data directory, hidden test mode,
STARFOX_TEST_SF2_ENDING=1 and STARFOX_TEST_NATIVE_ONLY=1. The ending
selector applies only on the first boot. The normal campaign input fixture
still drives the seek. This is a scene test, not a campaign completion test.
In the current fixture, an unpaced 68-frame run from slice 4253 reaches the
carrier at 4320 (zero-based). Starting at 4313, 4733 and 5093 reaches the
closer stern, Dragon close-up and Dragon side view respectively. Compare
the actual scene title before accepting the result. Unpaced shots check
silhouettes and layers. Use paced sequences for motion.

### Windows GPU observations

The Nintendo logo retest at slices 135, 147 and 159 shows the gold
texture crossing the left edge, middle and right side in that order.
All three native-only GPU runs reported 83 geometry packets with no
rejects. These captures establish direction, not the pace of the last
few frames.

Native-only D3D12, 400×224 canvas, 2× scale, ray tracing off. The targeted
ending runs showed the stern continuing past the old right edge at 4380,
an unbroken outline across that edge in the Dragon close-up at 4800, and
the tail crossing the left edge at 5160. Each reported zero rejected draws
on its last frame. These observations do not establish motion quality.

The 4380 Cannon Betrayer retest used the Windows test build with the
fly-in queue. Software, GPU, GPU Fast and Modern each reported 37
geometry packets and zero rejects. The last three produced identical
800×448 captures. The software frame also extends the stern to the
right edge. The 741 pixels with a channel difference greater than 10
were in columns 240–319 near the bow. Investigate this separately from
the stern cutoff. These runs requested each mode through the menu test
override and can share underlying SF2 rendering code.

Mirage Dragon at 5160 had 42 packets and zero rejects in all four
settings. The GPU captures matched byte for byte. Gaps between the
individual segments are visible in both software and GPU. The former
viewport edge did not cut off the tail in this shot.

Comparing frames 5154–5172 every three slices against the original
PPU picture showed that the gaps also exist in the source and that
the enhanced poses led it by two jobs. Credits now use the same queue
as fly-ins. Comparing green-channel masks above 75 in the central
224 columns, rows 56–164, reduced the total differing pixels across
these seven software frames from 14,894 to 1,933. This is a check of
pose alignment. It does not prove per-pixel parity or frame pacing.

In the ordinary replay, 1247 showed the off-center explosion without a
bright central cluster. The flash at 1314 had a curved edge in the margins.
The previously rejected item was CLIPSHAPE, a plane command with no faces.
The Windows GPU replay now reports zero rejects there. At 10750 the room
continued to the right edge, the altitude scale and pointer were together
at the right, and the blaster gauge sat below its label. These shots do
not cover a textured bomb on Meteor or the Titania exit.

A separate software replay used the campaign until 5400, then held
Right and pulsed X for 12 of every 50 slices. At 5660 the smart bomb
arc extended through the old right boundary on a 480-wide frame.
This covers the space battle colour window only. The textured blast
on Meteor is tracked separately from the circular window below.

### Meteor and Queen Dragon (7b1cae17, 60feb283)

The native-only `starfox2_meteor_bomb` test follows the campaign with
controller input, clears an interception, reaches stage 4 mission 0 at
slice 9515 and observes the player bomb child. At slice 10018 the
800×448 software capture shows a circular window across both native
edges. Samples outside the original frame matched the three-step blue
increase on 49 left and 99 right rows relative to the outer margins.
The test renders and checks those pixels even without a capture path.

The source bomb child switches to a null shape and a colour window on
detonation. This route did not reproduce the separate orange textured
fireball. It does not benchmark the fight or verify the post-defeat turn.

The Windows build also replayed 1314 at 800×448 under Software, GPU,
GPU Fast and Modern. Each last frame reported 70 geometry packets and
zero rejects. The three GPU captures were byte-identical. The bright arc
crossed the former playfield edge in software and GPU. GPU samples at
1318, 1321 and 1325 showed the expanded arc followed by the fade with
no rectangular side strip. These are unpaced captures, so motion between
source frames remains a separate test.

### Door and texture follow-up

The first campaign entrance showed cyan at slice 9198 and outdoor scenery at
9204 beside KABE_AK4. The room walls appear later. Extending the straight
section of CHIKA_K2 while that door lacks surrounding walls covered the gaps.
The source presentation test checks six margin positions on slices 9198–9228
at widths 398 and 524 and fractions 0.25, 0.75 and 1. All 186 views passed.
The 2× Windows GPU capture at 9204 showed the passage reaching both edges.
The two rejected packets there were shadow passes. Other entrances and
post-core walls remain separate checks.

SF2 now records textured polygon meshes into the ordered GPU batch at
all distances. Previously a distant face switched to affine sampling when
the model origin passed its bounding radius. A 3:1 depth test checked the
expected texel before and after side clipping and compared direct pixels
with recorded raster replay at 1×, 2× and 4×. The regular GPU projection
shader is unchanged. The CPU cost of preparing spans and ray-traced
appearance need separate checks.

At slice 9204 the new 800×448 GPU replay showed walls reaching the edges.
At 11100 the BLASTER bar and altitude ticks occupied the right margin.
All 40 batches stayed resident in each run. At 17519 the software and
GPU captures showed both textured Titania panels and the roof at source
frame 2889. Even after disabling filters and bloom, the fractional active
picture crop caused 988 mismatches across three texture samples. Rounding
the crop symmetrically gave identical pixels in all three regions (8,937
pixels total). Outside them, 12,122 pixels differed by at most five levels
per channel. Recheck with `tools/check_starfox2_renderers.py` using
`--titania-panels`. Check the Venom roof and the Andross tunnel separately.

### Sprite edges and HUD

A shared-owner regression reproduced an outer sprite segment disappearing
when the centre retained a partially covered source pose. Unverified sprites
that overlap the original bitmap now extend that same pose into the margins.
Fully verified sprites move as a unit, including non-dust sprites with an
unrelated sibling. The tests exercise both edges. A native fallback can
still step on source ticks.

`--pigma-blast` checks battle 3 on software and D3D12. At slices 13990,
13993, 13996 and 13999 the red contribution faded through 123, 90, 57
and 24 across the left boundary. All 49 D3D12 batches stayed resident.
The compositor test separately moves a radius-24 circle entirely outside
the source playfield at x = −38 and 294. The previous visibility test
discarded both. Live exterior rows now qualify without a centre sample,
while stale and disabled windows stay excluded.

At Titania slice 17519, textured models now supply ray geometry while
depth-correct spans provide colour. The D3D12 replay kept shadows and
reflections resident for 40 batches with no software replays. This tests
the panel scene, leaving the tunnel and other camera angles to check.
Source-plane cuts use the clipped caster list for shadows. Resident
reflections still omit these cut meshes. The separate DXR replay path
darkened the Titania base and forced 40 replays in 40 frames, so it
is not used as a workaround. Corrected texture spans also lack the
native triangle path's per-sample MSAA edge coverage.

The altitude scale, waterline and moving pointer now follow the displayed
BLASTER group inset and custom offsets, including the GPU recovery path.
The tests cover 256, 288 and 400 pixels and custom signed offsets.

### Scenery during turns and shot changes

The compositor tests include the retired tilemap case where rows 14 and
15 could expose stale white ink, with row 16 kept visible. Fractional
scroll also preserves the Game Over side treatment and interpolates
rounded endpoint offsets in Mode 2 so a horizontal turn does not move a
stationary rolled horizon vertically at the outer edges.

At campaign slice 5379 the model job changed while the horizontal scroll
was still 739. The new value of 754 arrived at 5380. Capturing just the
first value per job left the scenery behind. The compositor now refreshes
the destination each presentation while retaining the prior job's endpoint.
The compositor regression failed before the fix and passed afterwards,
including late Mode 2 vertical offsets. During slices 5378–5391 the outer
65 columns on both sides of a 398-wide render matched a separate reference
render with intermediate scroll and vertical offsets supplied directly.

The campaign changed DEMOMODE at 8956, before the camera jumped at 8963.
The presentation test checks that motion continues at 8956, then resets at
8963, 9101 and 9197. All four checks passed. The shot tracker uses a
512-unit displacement threshold during scripted sequences. The diagonal
Astropolis cut is covered by a coordinate test using the SUISEI path
constants. The entrance test now goes through the same delayed display
queue as the Windows runtime and checks that each displayed cut resets
interpolation.

During the Astropolis fly-in the source camera changes two model jobs
before its corresponding background reaches the display. The software
campaign replay showed aligned changes at 53729, 53880 and 54013 after
queuing the geometry with its bitmap and cut flag. The tunnel at 54013
also uses the new palette. A hidden native-only D3D12 replay at 53880
showed the ship against the matching sky with four geometry packets
and no rejected draw. Smaller camera moves still need review.

### Targeting and growing sprites (7b1cae17, f3192b69, fef5ce61)

Two 4× regressions failed before their respective changes. Both passed
afterwards at five poses spaced a quarter of a source tick apart. The
first checks the target arrow, label, guides and altitude cursor over
restored geometry, including the late overlay mask. The second checks a
sprite growing from four to five units, where the original left and top
edges moved a full source pixel at once. The renderer now places the
edges at output resolution and preserves source sampling at each endpoint.

The updated Windows executable ran 150 paced frames in each of Software,
GPU, GPU Fast and Modern in the first battle. Each run produced 143–145
intermediate poses and ended with zero rejected packets. The GPU capture
shows the label and guides during an explosion with an open radio box.
Software took 2.695 seconds and ended 11 source slices later than GPU.
These captures cannot establish frame parity. Twin plasma in the tunnel,
the orange Meteor fireball, and the opening and closing radio animation remain open.

### Radio transitions (ac37f023, 53e14d30)

During the battleship victory sequence MESSAGECOUNT was zero while the
displayed portrait still occupied 24, 10 and 2 rows at slices 12273,
12276 and 12279. The host now reads the displayed border even after the
counter clears. A single pair of matching edge colours also occurred in
unrelated scenery at 9131. The compositor checks the inner border and
four actual portrait heights, excluding transparent corners.

The solid-wall test failed with the previous border check. The compositor
suite now passes with all four heights at each of the three message
positions. In hidden native-only GPU captures the portrait was opening at
12120, occupied the expected final two sizes at 12276 and 12279, and was
gone at 12282.

In a separate test harness, the campaign replay requested the transform
message in the first tunnel at 9390 (message index 55). This was a forced
dialogue trigger, with the original game drawing the animation. A software
comparison at 796×448 rendered identical geometry twice with radio artwork
enabled and disabled. At 9541 the difference covered rows 328–415 because
white wall pixels extended both borders. MMESSAGE.INC clears the four
corners and paints the neighbouring inner pixels. Checking these markers
limited the difference to 332–413. Across all 261 slices from 9389 through
9649 there were zero changes outside the combined portrait and message
bounds. The artwork was present continuously from 9397 through 9580 and
cleared at 9581. Other message heights, languages and GPU tunnel transitions
still need comparison.

The displayed bitmap can lag behind FRIENDMSG_Y when a speaking portrait
moves. The compositor now checks border pixels at all three authored
positions (35, 139 and 151). Tests confirmed identical output with either
other position reported by the game, including 2, 10, 24 and 40 pixel
portraits, speech and the adjacent white wall.

### Projectile stages and stripe wipes

PPATHDAT.ASM advances the same weapon through the shape sequences in
EGDATA.ASM's plasma_tab. Previously a change of header reset motion. A
regression reproduced the snap before the change and passed with forward
transitions enabled. Reversing the sequence, changing the lifetime or
switching to an unrelated sprite still resets motion.

The tunnel replay between 9300 and 11100 captured 60 PLASMA1S to PLASMA1
changes. Isolating each pair of actual sprite packets and drawing five
fractions at 2× produced five distinct coverage bounds for all 59 visible
pairs. The remaining pair at 9645 was above the top of the canvas. This
checks initial plasma movement, not the whole upgraded beam sequence.

The striped wipe regression failed on the former margin fallback. The
updated compositor passed inverse dual-window checks on both bitmap planes,
with and without scenery extension, in software and resident model tests.
The exact Venom rock encounter remains unverified.

### Titania and viewport crossings

At Titania slice 15309 the first visible source row opened its wipe at
x=2, while the next row opened at x=0. Sampling x=0 across the left margin
turned the two-pixel difference into 228 black output pixels at 960×448.
The compositor now evaluates the mission wipe across the wide picture.
Replaying 15309 reduced black pixels in columns 0–227 of rows 32 and 33
from 228 each to zero. The guard above stayed black. This reproduces the
Titania seam, not the exact Andross scene.

In software at 16981 and 17049, the base rose while the bottom of its
walls stayed clipped at the same ground line. All 208 sampled Titania
shadow packets had the local Y row flattened. The dark Moai at 16981 was
a normal draw. These samples cannot rule out other intermittent shadows
or verify the rising tree. A separate unlit beam test failed before
applying source clipping planes to emissive draws and passed afterwards.

The fleet regression passed 64 combinations of poses, scales, widths and
handoffs between normal, horizontally culled and repacked model records.
In credits the Hal Bird sequence submitted 1,233 packets across 258 jobs,
all with a presented pose. Neither check establishes pixel-level alignment
of Hal Bird lines or rules out the reported return-flight flicker.

Repeat the edge crossings with software, fast and GPU settings at original
aspect, 16:9 and ultrawide. Compare consecutive frames at native and
interpolated rates, including the transition into and out of each scene.

### Additional Windows checks

The headless compositor passed horizontal Mode 2 offset-table motion
on both background planes at 1× and 4×, including wrapping. The HUD tests
exercise the three charge capacities at the leftmost custom position.
The widest charge frame starts eight pixels before the BLASTER anchor.

The native-only battle 13 probe at offset 5376, rotation 1, ran 768
slices through 59303. The older stress binary had failed at 58684.
All 32 rejected packets in the new probe were player shadows with no
surviving native ink. This does not establish whether the shadows were
occluded. Separately, late horizontal GSU rejects now keep a shadow's
selected point stream and flattened transform. The presentation test
checks both margins and excludes these extra draws at original width.

With `--forced-recovery --slice 946 --frames 112`, D3D12 Accurate and
Fast both recovered the intro flash locally after injected submission
failures. The final 2× image reduced to logical size matched software
within two channel levels. Neither trace showed a scene readback.
This exercise checks recovery correctness and does not measure steady FPS.

### Follow-up on the tester's second pass

* **Target and green guides** (7b1cae17). DISPLAY.ASM clears the enemy
  pointer after publishing the second string. Looking it up later identified
  only 208 of 648 jobs with tagged text. Capturing at the store identified
  all 648 on the same controller route. Tests cover changes of target, a
  large move by the same target, and shared green triangle endpoints.
* **Asteroids and debris** (bc6f531e, c943cf71). Overlapping sprites with
  a shared bitmap owner can now move independently. Verify front to back,
  discounting pixels already proved to belong to the front sprite. Each
  sprite needs its own visible ink. The overlap test failed before the fix
  and passed at 1×, 2× and 4×. This does not prove every asteroid orbit.
* **Radio and boss HP** (ac37f023, 707b80d0). The right corner notch
  is at x177, one pixel before the vertical border. Tests keep the wall
  visible through that notch and protect the border. A guide crossing a
  health row no longer removes the whole row during depletion.
* **Astropolis** (f3192b69). Replay the recorded 400→940 and 78→795
  changes in the camera's 1024-step domain. The compositor test checks
  late updates in the same scene generation, true wrap and isolated rows.
* **Entry and credits** (85d999cf, 350a4135, 0bed1bd8, eb2f3bf2).
  Completed draw records now retain geometry when the object list lookup
  fails. Unknown identities cannot borrow the preceding pose. A distant
  recovered wall cannot end the entrance continuation early. The real
  replay passed 186 entrance views and four shot checks. Mixed face/line
  coverage for credits is a fixture test, not a new end-to-end victory.
* **Player shadows**. The same native-only battle 13, rotation 1, offset
  5376 replay now reports 2,835 supported and zero rejected draws over 243
  samples. A shadow with no surviving pixels needs proof that every inked
  sample was covered by a later owner or HUD write. A single uncovered
  sample still fails the test. This does not establish fire-pillar behavior.

The Windows tester build with SHA-256 prefix `F0A69977` passed all 13
renderer/backend selections for a 60-frame run from slice 9500. The
comparison groups software, Direct3D 11 and the resident GPU backends
separately. The same build passed the Titania DXR panel, motion recovery,
TAA flash and MSAA flash checks. In `--plasma-pace`, all 360 batches stayed
resident with 357 intermediate poses. Total time was 6,575 ms, with 104
frames over 20 ms. The worst frame spent 27.5 ms in simulation and 12.4 ms
in composition. This is still a performance failure despite no readbacks.

### Game Over and moving clip planes

Build `C3702581` recognizes both passes of the CLIPSHAPE controller.
At slice 35587 the shadow job uses header $96C9 and streams $10D779
and $10D77F. USHAPES.ASM defines two opposite planes and no drawable
faces there. The former rejection did not represent a missing letter.
For a continuous owned mesh with a translating plane, the cut now follows
the interpolated pose. The presentation suite checks midpoint, endpoint
and reversal and passed the live target, entrance, particle and logo tests.

The new `--game-over-pace` check seeks to 35515 and requires resident
draws before and after blanking. Of 120 frames, 108 submitted model
batches. All stayed resident with zero final rejected draws under GPU
Fast and in a separate GPU run with DXR and enhanced lighting. The DXR
run still took 74.6 ms on the first frame, including 46.9 ms in submission.
These headless runs exercised the same transition but did not measure a
continuous playthrough or swapchain latency.

The plasma tunnel kept 360/360 batches resident, with 355 intermediate
poses and four frames above 20 ms in this run. Timing varies between
runs. Motion recovery, Titania DXR and both intro flash checks passed.
The separate 70,000-slice scan checked eligibility only. Its 5,718
exceptions were radio frames handled by the host's radio override.
That scan does not establish actual GPU residency across the campaign.

### Fractional backgrounds and ray tracing startup

All 48 full RGBA hashes in the fractional-scroll comparison matched after
skipping the unused integer scenery passes. The compositor suite and the
13-way 60-frame tunnel comparison passed on the compositor revision.
Build `0B6AD1ED` additionally requests model ray geometry during loading.
The shadow probe alone had used CPU triangles. The new `--pace-dxr`
option for the two paced replays disables portable shadow substitution
and reports work time separately from the frame limiter.

On this build the DXR tunnel submitted 360/360 resident batches, and
Game Over submitted 108/108. The last tunnel run exceeded 16.67 ms of
work on 59/360 frames, with 20.81 ms at the 95th percentile. Two runs
with detailed submission tracing exceeded that budget on 2 and 10 frames.
The isolated 25 ms submission did not recur under tracing. No confirmed
steady-state speedup or SF1/EX parity yet. The new build passed Titania
DXR, motion recovery and both intro flash checks.

### Tunnel plasma replay on Windows build `5A6847D1`

Mode 2 now shares offset lookups up to the next eight-pixel fetch boundary.
The compositor suite compared ink and coverage against scalar sampling in
64 configurations. All 48 fractional-scroll frame hashes matched. In
instrumented runs the mean plane drawing time fell from 2.42 to 1.30 ms.
The GPU rasterizer also reserves upload space in blocks as shots grow.
In the short diagnostic interval (scene indices 3 through 34), raster calls
over 250 microseconds fell from 22 to one. Neither probe ships in the build.

The clean 360-frame `--plasma-pace --pace-dxr` replay kept all batches
resident with no scene readbacks or GPU replays. It produced 356 intermediate
poses. Work excluding the limiter exceeded 16.67 ms four times, with a
95th percentile of 13.03 ms. Including the limiter, 17 frames exceeded
20 ms and the first took 37.32 ms. The offscreen runner waits for GPU idle
after limiting, so these numbers cannot establish live display pacing.

The 13-way renderer check passed at slice 9300 for 60 frames per mode.
Pigma, Titania DXR, motion recovery and the temporal and MSAA flash
checks also passed. This replay does not cover the orange Meteor blast.

### Whole-replay coverage on Windows build `8EBAE5A9`

The final frame reported zero rejections even when nine earlier frames
had them. A diagnostic replay found T_HAKO_ROOF shadow passes at zero-based
ticks 9523, 9529 and 9538. None had surviving shadow ink. The projected
footprints included blank ground, so forcing them through could create
spurious shadows. The renderer retains the coverage guard. The test host
now counts frames containing these unconfirmed shadows separately and
reports the first slice of any other rejection. Tests exercise a single
uncovered sample, recovery on the next draw, and a rejected non-shadow.

| Replay | GPU batches resident | Unconfirmed shadow frames | Other rejection frames | Work over 16.67 ms |
| --- | --- | --- | --- | --- |
| Plasma, DXR | 360/360 | 9 | 0 | 2/360 |
| Plasma, GPU Fast | 360/360 | 9 | 0 | 1/360 |
| Game Over, DXR | 108/108 | 0 | 0 | 3/120 |
| Game Over, GPU Fast | 108/108 | 0 | 0 | 2/120 |

The two plasma runs still had 15 and 20 frames above 20 ms including
pacing. Motion recovery had 329 history frames out of 360 and no rejected
draws. Pigma, Titania DXR, TAA and MSAA flash checks passed. The live
presentation suite passed 648 tagged jobs, 186 entrance views and four
camera checks. Rejection counts cannot detect geometry omitted before
capture or prove that every accepted pose looks correct.

### Campaign midpoint scan on Windows build `9EB76F70`

Run `starfox2_presentation_tests SOURCE_ROM SYMBOLS tests/fixtures/starfox2-campaign.txt --scan-campaign`
to check the intermediate pose at 400×224 on every new bitmap job.
The callback accepts submissions without drawing them on a GPU. This
measures draw eligibility. This historical scan used the shorter recording
that diverged before victory. It did not check the revised finale.

The 77,566 slices yielded 18,955 bitmap jobs. Jobs with rejections other
than unconfirmed shadows fell from 559 to 223 after the empty sprite check
and to 170 after retaining late side-plane shadows across the camera.
The source exits MDSPRITE before texture lookup at zero size. Speculative
texture resolution had caused 790 dust and 21 WALLFLASH rejections.
Any contradictory visible source ink still selects the native fallback.
All 57 tracked side shadows with pivots behind the eye retained a pose.
The test separately requires the fire-column duplicates and plane-only
controllers to stay out of the model list.

Unresolved cases include 1,420 jobs with unconfirmed shadows. The other
170 jobs included 167 shadow rejections with surviving source ink and
three signed size overflows with no surviving sprite ink. The latter
were EXPLOSION3, BOOST and RING_MARK at zero-based ticks 20720, 41816
and 66610. These counts are diagnostic and do not establish visible loss.
The DXR plasma run retained 360/360 batches, with two frames above 16.67 ms
of work and 22 above 20 ms including pacing. Pigma, Titania DXR and
motion recovery passed.

### Near-camera sprites and shadow coverage, build `553F2D9C`

All three negative sizes came from signed doubling in MFAST_PROJECTPNT.
The native and widened projections were both outside the 400-pixel canvas
with room for a maximum-size sprite. No owner ink survived. Presentation
now skips those empty slots only when all three checks hold. Interpolation
uses the uncapped diameter for the depth calculation and applies the cap
afterward. A test follows a 256-to-1024 projected diameter at five poses.
All retain the 240-pixel limit.

Shadow validation now indexes the earliest possible writer for each
owner, including sprites, dust and particles. HUD writes can occlude
partially visible shadows too. A gap covered only by an earlier or reused
effect owner still fails. The 18,955-job midpoint scan produced 1,091 jobs
with unconfirmed shadows and 22 with other rejections. All 57 tracked
camera crossings retained a pose.

The 36-frame replay from slice 20705 in software, GPU Accurate and GPU
Fast went from eight other rejections to zero affected frames per mode.
Each still had 34 frames with unconfirmed shadows. Both D3D12 GPU runs
kept 36/36 batches resident. The DXR tunnel kept 360/360 batches resident
and had one frame above 16.67 ms of work. The first took 23.99 ms.
Including pacing, 12 frames exceeded 20 ms. GPU checks now require the
recovery trace to be enabled and reject unexpected pre-submission CPU
replays in addition to scene readbacks.

Forced recovery at 2× matched software in both D3D12 modes over the
60-frame test from slice 9500, with no scene readback. The two intro
flash runs reported 110 TAA and 82 MSAA resolves with 112 resident
batches each. Motion recovery, Titania DXR and Pigma passed.

### Visible shadow crossings on Windows build `516F4D4A`

At zero-based ticks 28126, 28131, 66748 and 66753 the camera crossed
a shadow pivot with 406, 81, 41 and 17 source pixels still visible.
The coverage check now requires a matching shadow draw record, at least
half of the pixels directly on the projected mesh and 99% within two
pixels before allowing this exception to the centre-depth check.
The 18,955-job scan retained all four poses and all 57 side-plane
poses. Jobs with other rejections fell from 22 to 18. The 1,091 jobs
with unconfirmed shadows remain unresolved. A diagnostic run using
integer projection for all shadow probes raised other rejections to 36.

The 36-frame unpaced replay from 28100 had zero other rejections in
software and GPU Fast. The paced `--shadow-pace` test on D3D12 produced
56 intermediate poses and kept 72/72 batches resident with and without
DXR. No scene readbacks or CPU replays occurred. First-frame work was
38.25 ms on GPU Fast and 37.66 ms on DXR. Submission accounted for
17.23 and 15.49 ms respectively. The 95th percentiles excluding the
limiter were 14.07 and 11.95 ms. The plasma DXR test kept 360/360
batches resident. Motion recovery passed.

### Ordered raster output reuse

The first raster draw still cycles its output buffers. Later raster draws
in the same scene can reuse those buffers once the previous result has
been merged into independent scene storage. Upload buffers still cycle.
All 13 renderer combinations passed at slice 9300 for 60 frames. The
2x D3D12 final captures matched the pre-change SHA-256 in Accurate,
Fast and Modern. Pigma, Titania DXR, motion recovery and both intro
flash checks passed.

Shadow crossing kept 72/72 batches resident in both configurations.
First-frame submission took 10.35 ms without DXR and 12.47 ms with
DXR. Total first-frame work was 28.01 and 40.96 ms respectively.
Two frames in each run exceeded 16.67 ms excluding the limiter.
The traced DXR run took 31.68 ms on its first frame, so the startup
spike remains variable. Plasma DXR kept 360/360 batches resident,
with 10.65 ms p95 work and 20.78 ms first-frame work. These are
offscreen measurements. Neither test reported scene readback or
CPU replay. Unconfirmed shadows still occurred in both scenes.

### Transparent shadow edges, build `FB35CFED`

For a verified CMODE 2 draw, a projection entirely on the transparent
checkerboard samples needs no later occluder. The regression sweeps
an edge across x=223 and checks the opposite row parity and an unknown
owner. The 77,566-slice midpoint replay reduced jobs with unconfirmed
shadows from 1,091 to 1,044 of 18,955. The other 18 rejections remain.
All 57 side and four visible camera crossings passed, as did 648 target
jobs, 186 entrance views and four camera checks.

The offscreen DXR plasma and shadow replays kept all 432 batches
resident with no CPU replay or scene readback. Excluding the limiter,
2/360 and 4/72 frames exceeded 16.67 ms respectively. The first frames
took 25.86 and 34.56 ms. Frame pacing and shadow coverage remain open.

### Effect endpoint reuse and raster warmup, build `17341EEF`

Cache 1x validation commands per captured packet, rebuilding for new
canvas dimensions. Live effects still project at each presentation phase.
Cached and fresh asteroid frames matched in colour and coverage on both
edges at 256, 400 and 512 pixels across three phases. The midpoint scan
kept the same 1,044 unconfirmed shadow jobs and 18 other rejections.

The loading probe now exercises up to nine layers of 2,048 spans before
the first animated frame. Traced D3D12 shadow submission took 3.30 ms
on frame one, versus 10.87 ms before these changes. The clean DXR
run took 3.16 ms for submission and 23.62 ms in total on frame one.

| Offscreen replay | First frame ms | Work p95 ms | Worst later work ms | Resident |
| --- | ---: | ---: | ---: | ---: |
| Plasma DXR | 21.68 | 11.58 | 13.91 | 360/360 |
| Shadow DXR | 23.62 | 12.62 | 14.81 | 72/72 |
| Shadow GPU Fast | 19.13 | 11.66 | 13.31 | 72/72 |

Each replay exceeded 16.67 ms excluding the limiter once. Including
pacing, 1, 2 and 6 frames respectively exceeded 20 ms. No scene
readback or CPU replay was reported. Pigma on both backends, Titania
DXR, motion recovery, TAA and MSAA flash checks passed. These runs
do not measure live display cadence or the extra loading time.

The same binary passed the 13-way renderer matrix at 9300 for 60
frames alongside the existing validation assets. Final captures agreed
within each backend group. The executable-only tester folder requires
separately provisioned game assets.

### Presentation and snapshot reuse, build `17FB1476`

Prepare the scaled presentation texture and colour-math staging space
under the loading screen. Rotate previous and current presentation
buffers and unpack source background rows in groups of eight pixels.
The scalar comparison matched 524,288 pixels across 65,536 plane
combinations. The 77,566-slice scan retained 648 target checks, 186
entrance views and four camera checks. The rejection counts stayed
at 1,044 unconfirmed shadow jobs and 18 other jobs.

| D3D12 offscreen | Work p95 ms | Work over 16.67 ms | Paced p95 ms | Paced over 20 ms |
| --- | ---: | ---: | ---: | ---: |
| Plasma DXR | 11.85 | 5/360 | 17.96 | 5/360 |
| Shadow DXR | 12.89 | 1/72 | 18.57 | 2/72 |
| Shadow GPU Fast | 12.58 | 0/72 | 20.01 | 5/72 |

All 504 batches stayed resident without scene downloads or CPU replay.
Only the non-DXR shadow run kept its first frame under 16.67 ms.
Direct3D 12 Accurate, Fast and Modern matched the earlier 2x slice
9360 final frame. Pigma, Titania lighting, motion recovery and both
flash checks passed. Results vary between runs and include an offscreen
GPU idle wait. No claim of sustained live-display parity.

### Missed presentation deadlines, build `CFB1DDAB`

SF2 resets the display schedule on focus gain and when a presentation
misses another full output interval. Simulation and audio keep their
own clocks. The threshold checks cover 30, 60 and 120 Hz. Presentation
tests and motion recovery passed.

| Offscreen replay | First ms | Later work max ms | Paced p95 ms | Paced over 20 ms |
| --- | ---: | ---: | ---: | ---: |
| Plasma DXR | 20.29 | 14.96 | 18.07 | 5/360 |
| Shadow DXR | 26.02 | 14.94 | 20.12 | 5/72 |
| Shadow GPU Fast | 13.72 | 13.64 | 19.70 | 4/72 |

All three residency tests passed. First-frame DXR stalls and variable
paced intervals remain. These replays did not force a focus change.

### Scaled shadow outlines, build `6B5739D0`

CMODE 2 shadows now rasterize at the requested scale. Partial cells
keep the logical checkerboard anchored to the screen. A one-pixel sweep
at five phases passed at each scale from 2x to 10x. The presentation
test's `--scan-campaign-2x` mode checked command alignment and found
subpixel horizontal shadow edges in 8,286 of 18,955 midpoint jobs.
This is a count of recorded edges, not a measure of display cadence.
The scan retained all 61 crossings, 648 tagged target checks, 186
entrance views and four camera checks. There were still 1,044 jobs with
unconfirmed shadows and 18 with other rejections.

Motion recovery passed. All 504 battle batches remained resident.
Excluding the limiter, plasma DXR exceeded 16.67 ms on 1/360 frames,
shadow DXR on 2/72 and shadow GPU Fast on 0/72. Including pacing, 19,
4 and 2 frames respectively exceeded 20 ms. Plasma timing needs further
investigation before claiming a smooth 60 Hz presentation.

### SF2 animation sampling follow-up (Windows 3E62F254)

At normal speed the interpolator uses the last presentation deadline.
Full missed intervals fall back to wall time. Simulation and audio still
use the original clocks. The headless 60 Hz runs below exclude the first
interval from the clock comparison while the pacer starts.

| Replay | Frames | Wall steps off by >1 ms | Sample steps off by >1 ms | Paced frames >20 ms including startup |
| --- | ---: | ---: | ---: | ---: |
| Plasma tunnel DXR | 360 | 73/358 | 0/358 | 10 |
| Shadow crossing DXR | 72 | 22/70 | 0/70 | 3 |
| Shadow crossing GPU Fast | 72 | 12/70 | 0/70 | 0 |
| Game Over DXR | 120 | 22/118 | 0/118 | 6 |

All 504 battle batches and 108 Game Over batches stayed resident with zero replays. Motion recovery
passed separately with 329 history frames. The clock trace measures the
input to interpolation. It cannot establish distinct visible poses for
every sprite or smooth scanout on a live display. All ten plasma intervals
over 20 ms fit within 16.67 ms after subtracting the limiter wait.

On this executable the two intro flash runs retained 112/112 GPU batches
each (110 TAA and 82 MSAA resolves). Pigma's left-edge blast and fade
passed on software and D3D12. Both Titania side panels and the roof
matched at 2x, with resident DXR panel light levels of 175 and 51.
These unpaced image checks cover composition, not animation timing.

### Windows FABEB8D5 follow-up

* The compositor now uses the displayed portrait and text borders even
  after the live radio hint clears. The compositor suite passed with a
  zero hint at all four portrait heights and for the text panel.
* Recovered geometry with a recycled draw slot uses the same identity
  requirement as completed geometry. A headless ending demo sampled 5,754
  credits jobs with 30,747 draws, including 1,145 recovered. Every draw
  had a source object and presented pose. This does not prove line
  alignment, or cover the return flight before credits.
* A rejected stippled shadow with a unique source owner now draws its
  surviving pixels in painter order. The 2× midpoint scan of 77,566
  slices checked 18,955 jobs. All 18 jobs with other rejections used
  fragments matching source ink and position. The mesh rejections remain
  counted. No geometry was invented for the 1,044 unconfirmed jobs.
  All 61 camera crossings, 648 target checks, 186 entrance views and
  four camera checks passed.
* Synchronized frames now submit before the limiter. In the first
  offscreen DXR run, plasma, shadow crossing and Game Over had 1/360,
  2/72 and 3/120 intervals over 20 ms including startup. Their paced p95
  times were 16.77, 17.34 and 17.32 ms. All 542 submitted batches stayed
  resident. Motion recovery and both intro flash regressions passed.
  The Game Over spike at slice 35584 persists. Physical VSync needs
  separate verification.

### Windows follow-up (80CA50B0 and B042711F)

The first build ran 64 frames from slice 9300 in each of 13 configurations.
Software and the GPU, GPU Fast and Modern modes completed the tunnel.
Automatic selection, Vulkan and D3D12 retained 64 batches per GPU run.
D3D11 used compatibility rendering. This checkpoint doesn't cover every
map. The cached decompressor matched the earlier sampled VRAM and timing
checksum of 4130990302 through 35,640 slices.

The live Meteor window at 10018 had 49 tinted rows on the left and 99 on
the right. The separate `--meteor-fireball` route captured a 64×64
EXPLOSION5 material at slice 9964. At a controlled diameter of 144 pixels
the isolated burst matched its centered reference across both edges at
five phases. This checks the texture drawer. The reported close-up during
Queen Dragon has yet to be reproduced with the other layers present.

B042711F reuses alternating effect command buffers, skips offscreen
sprite rows, and rebases stale deadlines before catch-up. In the offscreen
DXR run the plasma tunnel, shadow crossing and Game Over kept 360, 72 and
108 submitted batches resident. Their worst work times after startup were
22.97, 17.50 and 21.05 ms. Eight tunnel intervals exceeded 20 ms after
startup. The slowest tunnel frame spent 12.02 ms in presentation. The
offscreen results vary between runs and don't establish steady 60 Hz.
