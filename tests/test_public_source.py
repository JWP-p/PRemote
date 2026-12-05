"""Guard against accidental publication of secrets, device state and staged data."""

import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("source_guard", ROOT / "tools/check-public-source.py")
GUARD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GUARD)


class SourcePublicationChecks(unittest.TestCase):
    def test_credentials_report_only_locations(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            path = root / "sample.txt"
            secret = "tskey-" + "auth-" + "synthetic" * 5
            path.write_text(secret)
            result = GUARD.inspect(root, [Path("sample.txt")])
            self.assertEqual(result[0]["rule"], "tailscale-enrollment-literal")
            self.assertNotIn(secret, repr(result))

    def test_signing_file_and_compiled_artifact_are_rejected(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "release.p12").write_bytes(b"synthetic")
            (root / "app.apk").write_bytes(b"synthetic")
            result = GUARD.inspect(root, [Path("release.p12"), Path("app.apk")])
            self.assertIn("private-state-or-signing-file", {r["rule"] for r in result})
            self.assertIn("compiled-or-archive-artifact", {r["rule"] for r in result})

    def test_symlink_does_not_read_its_target(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "linked.txt").symlink_to(root / "missing-private-file")
            result = GUARD.inspect(root, [Path("linked.txt")])
            self.assertEqual(result[0]["rule"], "symlink-not-audited")

    def test_git_index_catches_staged_secret_after_worktree_redaction(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            subprocess.run(["git", "init", "--quiet", str(root)], check=True)
            path = root / "sample.txt"
            path.write_text("tskey-" + "auth-" + "synthetic" * 5)
            subprocess.run(["git", "-C", str(root), "add", "sample.txt"], check=True)
            path.write_text("redacted working copy\n")
            self.assertEqual(GUARD.inspect(root, [Path("sample.txt")]), [])
            result = GUARD.inspect_index(root)
            self.assertEqual(result[0]["rule"], "tailscale-enrollment-literal")
            self.assertEqual(result[0]["view"], "git-index")

    def test_platform_constants_are_not_personal_credentials(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "source.txt").write_text("127.0.0.1\nfd7a:115c:a1e0::/48\nOpenAI OpCo, LLC\n")
            self.assertEqual(GUARD.inspect(root, [Path("source.txt")]), [])


if __name__ == "__main__":
    unittest.main()
