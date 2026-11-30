"""Asset-free tests of the exact Switch staging helper, not a console test."""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from stage_switch_package import stage


class SwitchPackageTests(unittest.TestCase):
    def setUp(self):
        scratch = ROOT / 'build/validation/active'
        scratch.mkdir(parents=True, exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(dir=scratch, prefix='switch-package-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.nro = self.root / 'fixture.nro'
        self.nro.write_bytes(b'asset-free staging fixture, not an executable')
        self.destination = self.root / 'dist/StarFoxEnhanced-switch'

    def test_app_folder_install_keeps_notices(self):
        app = stage(self.nro, self.destination)
        self.assertEqual(app.relative_to(self.root).as_posix(),
                         'dist/StarFoxEnhanced-switch/switch/StarFoxEnhanced')
        self.assertEqual((app / 'StarFoxEnhanced.nro').read_bytes(), self.nro.read_bytes())
        for name in ('README.md', 'ASSET_BUILDER.md', 'CREDITS.md', 'THIRD_PARTY_NOTICES.md'):
            self.assertEqual((app / name).read_bytes(), (self.destination / name).read_bytes())
        for name in ('licenses/lodepng/LICENSE', 'licenses/fonts/README.md',
                     'licenses/fonts/misaki.txt', 'licenses/asteroids/LICENSE'):
            self.assertGreater((app / name).stat().st_size, 0)
        self.assertEqual(list(self.destination.rglob('*.nro')), [app / 'StarFoxEnhanced.nro'])

    def test_updates_preserve_user_files(self):
        app = stage(self.nro, self.destination)
        names = ('Starfox-Assets.BIN', 'Starfox-MSU1.PAK', 'pregame.cfg',
                 'input-bindings.cfg', 'starfox-ex.srm', 'states/123-0.sfe')
        for name in names:
            path = app / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'user fixture: ' + name.encode())
        self.nro.write_bytes(b'updated staging fixture')
        stage(self.nro, self.destination)
        for name in names:
            self.assertEqual((app / name).read_bytes(), b'user fixture: ' + name.encode())

    def test_missing_nro_does_not_stage_partial_package(self):
        with self.assertRaises(ValueError):
            stage(self.root / 'missing.nro', self.destination)
        self.assertFalse(self.destination.exists())


if __name__ == '__main__':
    unittest.main()
