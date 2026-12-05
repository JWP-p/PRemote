"""Pin downloaded Android build inputs and reject substitutions."""

import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("android_dependencies", ROOT / "tools/fetch-android-deps.py")
DEPENDENCIES = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(DEPENDENCIES)


class AndroidDependencyChecks(unittest.TestCase):
    def test_edited_jar_is_rejected(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            expected = hashlib.sha256(b"expected dependency").hexdigest()
            (root / "sample.jar").write_bytes(b"changed dependency")
            with self.assertRaises(ValueError):
                DEPENDENCIES.verify(root, [{"filename": "sample.jar", "sha256": expected}])

    def test_extra_jar_cannot_enter_the_classpath(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            data = b"expected dependency"
            (root / "sample.jar").write_bytes(data)
            (root / "unexpected.jar").write_bytes(b"unexpected dependency")
            with self.assertRaises(ValueError):
                DEPENDENCIES.verify(root, [{"filename": "sample.jar", "sha256": hashlib.sha256(data).hexdigest()}])

    def test_symlink_cannot_replace_a_pinned_jar(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "sample.jar").symlink_to(root / "missing-target")
            with self.assertRaises(ValueError):
                DEPENDENCIES.verify(root, [{"filename": "sample.jar", "sha256": "0" * 64}])


if __name__ == "__main__":
    unittest.main()
