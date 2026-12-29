# Nintendo Switch homebrew build

The release archive contains the native homebrew application at:

`switch/StarFoxEnhanced/StarFoxEnhanced.nro`

Copy that folder to the `switch` directory on a homebrew-enabled Switch SD
card. You may rename the application folder. Before launch, create
`Starfox-Assets.BIN` on a PC with the standalone asset builder and place it
beside the NRO. For the packaged folder, that is:

`sdmc:/switch/StarFoxEnhanced/Starfox-Assets.BIN`

The application never contains a retail ROM. The optional MSU-1 companion can
also be copied beside the NRO as `Starfox-MSU1.PAK`.

To enable the optional Star Fox 2 experience, create its separate companion on
a PC with your own supported Star Fox 2 cartridge dump:

```text
starfox_asset_builder --starfox2 "Star Fox 2.sfc" Starfox2-Assets.BIN
```

Copy `Starfox2-Assets.BIN` beside the launched NRO, in the same directory as
`Starfox-Assets.BIN`, then launch the game and select Star Fox 2 from
EXPERIENCE. Build this companion on the PC; there is no console file picker.
Original and EX still use the required `Starfox-Assets.BIN`.

Use full-memory Homebrew Menu (title takeover, holding **R** while launching
a game), not the Album applet. The supported launch mode is full memory;
the NRO's file size alone does not describe its runtime memory requirement.

## PortZone / store installation

PortZone maintains its install metadata in its own repository; a top-level
`portzone.json` here is neither required nor read. Its install step can select
the release asset ending in `-switch-homebrew.zip`, extract the archive prefix
`dist/StarFoxEnhanced-switch/switch/` to `sdmc:/switch`, and launch:

`sdmc:/switch/StarFoxEnhanced/StarFoxEnhanced.nro`

The current source stages the README, asset-builder guide, credits and notices
inside the app folder as well as at the archive root. App-folder-only installs
therefore retain them. Older releases (including 0.0.8.8.3) have those documents
only outside the `switch/` subtree; this packaging improvement applies to the
next build, not retroactively to already published archives.

For current source, the folder layout is:

```text
switch/StarFoxEnhanced/
  StarFoxEnhanced.nro
  Starfox-Assets.BIN       player-provided, required; made on a PC
  Starfox2-Assets.BIN      player-provided, optional Star Fox 2 game data
  Starfox-MSU1.PAK         optional music companion
  pregame.cfg             generated settings
  input-bindings.cfg      generated controller bindings
  hud-layout.cfg          generated HUD layout
  touch-layout.cfg        generated if a touch layout is saved
  starfox-ex.srm          generated EX save RAM
  states/                 generated save states
  README.md, ASSET_BUILDER.md, CREDITS.md, THIRD_PARTY_NOTICES.md
  licenses/
```

Settings and saves use the launched NRO's directory, including renamed app
folders; existing legacy settings are migrated without overwriting new files.
The fallback app directory is `sdmc:/switch/StarFoxEnhanced`. Generated files
are not installation requirements; installers must preserve them on update.
Older builds used SDL's platform preference paths for settings and saves.

### Optional music companion

`Starfox-MSU1.PAK` is the optional **MSU-1 soundtrack companion**, not the required
game data or a ROM. Without it the game uses native SPC music and sound effects.
The existing companion is published as a separate asset on v0.0.8:
[download Starfox-MSU1.PAK](https://github.com/kandowontu2/starfox-enhanced/releases/download/v0.0.8/Starfox-MSU1.PAK)
(226,198,054 bytes).
It contains the SunlitSpace542 PCM set (based on Aelieth's Church of Kondo set,
with additions/remapping), packaged into this project's lossless archive.
See [credits](../../CREDITS.md#optional-msu-1-music-companion) and
[the pinned source/rights notice](../../THIRD_PARTY_NOTICES.md#star-fox-msu-1-pcm-set).

The project maintainer permits redistribution of this published music pack;
PortZone may link the official download for its optional music input. Retain
the source attribution and project notices. The label "Optional MSU-1
soundtrack" avoids confusing it with the game's native/original SPC audio.

## Audio latency

The current source requests a 512-frame AUDOUT period (about 10.7 ms at
48 kHz), uses an 8 ms startup lead-in, and bounds queued source audio to
100 ms. If rendering stalls, old queued playback is discarded while the
SPC and MSU state continue normally; music and effects use the same queue.
The 100 ms ceiling is not a measured end-to-end latency guarantee.

An immediate-delay report is still awaiting an on-device retest. Check with
wired headphones as well as the normal TV/Bluetooth output, and report the
build version and whether the delay changes during play. The host queue
regression test cannot validate console/TV/Bluetooth buffering.

## Optional NSP forwarder

`package_switch_nsp.ps1` creates an NSP *forwarder* for the NRO by invoking
[NTON](https://github.com/rlaphoenix/nton). Install NTON on the PC, put a
`prod.keys` dumped from your own console at `$HOME/.switch/prod.keys`, then run:

```powershell
.\package_switch_nsp.ps1 `
  -NroPath .\switch\StarFoxEnhanced\StarFoxEnhanced.nro
```

The forwarder expects the NRO to remain at
`sdmc:/switch/StarFoxEnhanced/StarFoxEnhanced.nro`. NTON writes the generated
NSP to `Desktop/NTON`.

No console key is included, requested, logged, or uploaded by this project.
An NSP forwarder requires a modified console and may carry console/account-ban
risk. The `.nro` through the Homebrew Menu is the supported default.

## Source build

Use devkitPro's `devkita64` environment with the `switch-dev` and
`switch-portlibs` groups installed:

```bash
DEVKITPRO=/opt/devkitpro tools/build_switch.sh
```

The build uses SDL 3.4.14 plus a pinned open libnx backend because upstream
SDL's official Switch backend is distributed only through its NDA-gated fork.
The exact backend revision and checksum are recorded in `CMakeLists.txt` and
`THIRD_PARTY_NOTICES.md`.
