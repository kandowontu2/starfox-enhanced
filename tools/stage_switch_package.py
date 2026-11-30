"""Stage the Switch app and notices without deleting user companions or saves."""
import argparse
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[1]


def stage(nro, destination, source=ROOT):
    nro, destination, source = Path(nro), Path(destination), Path(source)
    if not nro.is_file():
        raise ValueError(f"Missing built NRO: {nro}")
    app = destination / 'switch/StarFoxEnhanced'
    app.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(nro, app / 'StarFoxEnhanced.nro')
    notices = {
        'README.md': 'platform/switch/README.md',
        'ASSET_BUILDER.md': 'platform/mobile/ASSET_BUILDER.md',
        'CREDITS.md': 'CREDITS.md',
        'THIRD_PARTY_NOTICES.md': 'THIRD_PARTY_NOTICES.md',
    }
    for name, relative in notices.items():
        # Preserve the existing archive-root layout for manual installations.
        # Store installers that take only switch/ also retain these notices.
        shutil.copyfile(source / relative, destination / name)
        shutil.copyfile(source / relative, app / name)
    for relative, name in (
        ('third_party/lodepng/LICENSE', 'licenses/lodepng/LICENSE'),
        ('assets/fonts/README.md', 'licenses/fonts/README.md'),
        ('assets/fonts/misaki.txt', 'licenses/fonts/misaki.txt'),
        ('assets/models/asteroids/LICENSE', 'licenses/asteroids/LICENSE'),
    ):
        target = app / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / relative, target)
    shutil.copyfile(source / 'tools/package_switch_nsp.ps1', destination / 'package_switch_nsp.ps1')
    return app


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--nro', type=Path, required=True)
    parser.add_argument('--destination', type=Path, required=True)
    parser.add_argument('--source-root', type=Path, default=ROOT)
    args = parser.parse_args()
    print(stage(args.nro, args.destination, args.source_root))
