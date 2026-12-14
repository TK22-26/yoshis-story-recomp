"""Exercise the portable archive check with synthetic program files."""
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import check_package


class WindowsPackageTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "test.zip"
        self.files = {name: b"MZtest" for name in check_package.PROGRAMS}
        self.files.update({name: (ROOT / name).read_bytes() for name in check_package.document_names(ROOT)})
        self.files["data/"] = b""

    def check(self):
        with zipfile.ZipFile(self.path, "w") as archive:
            for name, data in self.files.items():
                archive.writestr(name, data)
        check_package.validate_package(self.path)

    def test_complete(self):
        self.check()

    def test_player_files_rejected(self):
        for name in ("data/yoshis_story.z64", "data/saves/save.bin", "data/settings.ini", "runtime.log"):
            with self.subTest(name=name):
                self.files[name] = b"sample"
                with self.assertRaisesRegex(ValueError, "allowlist"):
                    self.check()
                del self.files[name]

    def test_missing_dependency(self):
        del self.files["dxil.dll"]
        with self.assertRaisesRegex(ValueError, "missing"):
            self.check()

    def test_changed_document(self):
        self.files["README.md"] = b"unrelated data"
        with self.assertRaisesRegex(ValueError, "differs"):
            self.check()

    def test_empty_folder_required(self):
        del self.files["data/"]
        with self.assertRaisesRegex(ValueError, "empty data"):
            self.check()


if __name__ == "__main__":
    unittest.main()
