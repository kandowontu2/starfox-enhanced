# Preparing mobile runtime data on a PC

`starfox_asset_builder` creates the same version-bound `Starfox-Assets.BIN`
that the game normally creates on first launch. No ROM data is included in the
builder or in this repository.

On Windows, drag a supported unmodified `.sfc`/`.smc` ROM onto
`starfox_asset_builder.exe`, or run:

```text
starfox_asset_builder.exe "C:\path\to\Star Fox.sfc"
```

The output is `Starfox-Assets.BIN` in the current folder. Transfer that BIN to
the device and choose it from Star Fox Enhanced's first-launch file picker.
The app validates the BIN against its embedded patch/symbol manifest before
copying it into private application storage.

On Linux or macOS, run the matching native builder from a terminal:

```sh
./starfox_asset_builder "/path/to/Star Fox.sfc"
./starfox_asset_builder --starfox2 "/path/to/Star Fox 2 (USA, Europe).sfc"
```

Use the builder supplied with the game version you are installing. A companion
from another source-resource version may be rejected; rebuild it from your ROM
with the matching builder or import the ROM directly in the game.

Builds with Star Fox 2 support also accept a separate Star Fox 2 input:

```text
starfox_asset_builder.exe --starfox2 "C:\path\to\Star Fox 2 (USA, Europe).sfc"
```

This creates `Starfox2-Assets.BIN` and leaves `Starfox-Assets.BIN` separate.
Use the unmodified USA/Europe retail ROM or Japanese Classic Mini / Switch
Online ROM; a 512-byte copier header is accepted. First launch asks for Star
Fox before offering Star Fox 2. Canceling SF2 setup is safe: select its
unavailable experience and activate it to open the picker later. On Android
and iOS, use the existing touch or controller menu controls. Import the SF2
file only when the app asks for Star Fox 2; it does not replace the required
Original/EX file. See
[Star Fox 2 setup and current limits](https://github.com/kandowontu2/starfox-enhanced/blob/main/docs/STARFOX2.md).

On Android, choose the ROM or BIN through the system file picker. The app
validates it and installs a private copy, so selecting the file does not
require keeping access to its original provider after import. If the device
has no usable document provider, install or enable one before importing.

On iOS, the system picker can import both games. For File Sharing, copy
`Starfox-Assets.BIN` and the optional `Starfox2-Assets.BIN` to the top level of
the app's Documents folder, then relaunch. See [iOS installation](https://github.com/kandowontu2/starfox-enhanced/blob/main/platform/apple/IOS_INSTALL.md).

On macOS, use the picker or put the companion files beside
`StarFoxEnhanced.app`, then launch the app. Validated companions are installed
in writable application storage; the app bundle does not need to be modified.

The native Quest VR app currently imports only Star Fox/Starwing for Original
and EX. Its Downloads fallback accepts `Starfox.sfc`, `Starfox.smc` or
`Starfox-Assets.BIN`; it does not import or run Star Fox 2. Preparing
`Starfox2-Assets.BIN` on a PC does not add SF2 support to that VR host.

Supported inputs are Star Fox Japan 1.0/1.1, USA 1.0/1.1/1.2, Starwing Europe
1.0/1.1, and Starwing Germany 1.0. A 512-byte copier header is accepted.
