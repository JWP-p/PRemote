#!/usr/bin/env python3
"""Local source-publication checks. Findings contain locations, never values."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import stat
import subprocess
import sys

PRIVATE_PARTS = {".private", "private-output", "diagnostics", "screenshots", "__MACOSX", "xcuserdata"}
OUTSIDE_SCOPE = {"relay", "direct", "ios", "dist", "build", "out", "target"}
PRIVATE_FILES = {".DS_Store", "tailscaled.state", "usb-watch.json", "window_marker.json", "public-signing-password"}
PRIVATE_SUFFIXES = {".p12", ".pfx", ".jks", ".keystore", ".key", ".pem", ".mobileprovision", ".provisionprofile", ".pub", ".cer", ".crt"}
BINARY_SUFFIXES = {".exe", ".dll", ".so", ".dylib", ".a", ".o", ".obj", ".apk", ".aab", ".class", ".dex", ".jar", ".zip", ".dmg", ".pkg", ".msi"}
IMAGE_SUFFIXES = {".png", ".ico", ".icns"}
RULES = {
    "personal-home-path": re.compile(r"/" + r"Users/(?!Shared(?:/|\b))[^/\s\"'<>]+/|[A-Za-z]:\\Users\\[^\\\s\"'<>]+\\"),
    "tailscale-enrollment-literal": re.compile(r"tskey-(?:auth|api)-[A-Za-z0-9_-]{16,}"),
    "provider-token-literal": re.compile(r"(?:\bgh[pousr]_[A-Za-z0-9_]{20,}|\bgithub_pat_[A-Za-z0-9_]{20,}|\bAKIA[A-Z0-9]{16}\b|\bsk-(?:proj-)?[A-Za-z0-9_-]{24,})"),
    "private-key-block": re.compile(r"-----BEGIN (?:RSA |EC |OPENSSH |ENCRYPTED )?PRIVATE KEY-----\s*\n[A-Za-z0-9+/=\r\n]{32,}"),
}


def inventory(root: Path, tracked_only: bool) -> list[Path]:
    if (root / ".git").exists():
        args = ["git", "-C", str(root), "ls-files", "-z", "--cached"]
        if not tracked_only:
            args += ["--others", "--exclude-standard"]
        reply = subprocess.run(args, check=True, capture_output=True)
        return [Path(p.decode("utf-8")) for p in reply.stdout.split(b"\0") if p]
    if tracked_only:
        raise ValueError("--tracked requires a Git checkout")
    return sorted(p.relative_to(root) for p in root.rglob("*") if (p.is_file() or p.is_symlink()) and ".git" not in p.parts)


def inspect(root: Path, paths: list[Path], blobs: dict[Path, bytes] | None = None) -> list[dict]:
    findings = []

    def report(path: Path, rule: str, line: int = 0):
        findings.append({"file": path.as_posix(), "line": line, "rule": rule})

    for relative in paths:
        if relative.is_absolute() or ".." in relative.parts:
            report(relative, "invalid-source-path")
            continue
        path = root / relative
        if blobs is None and path.is_symlink():
            report(relative, "symlink-not-audited")
            continue
        if blobs is None and not path.exists():
            continue
        if blobs is None and not stat.S_ISREG(path.stat().st_mode):
            report(relative, "non-regular-file")
            continue
        if PRIVATE_PARTS.intersection(relative.parts) or relative.name in PRIVATE_FILES or relative.suffix.lower() in PRIVATE_SUFFIXES:
            report(relative, "private-state-or-signing-file")
        if relative.parts[0] in OUTSIDE_SCOPE:
            report(relative, "outside-public-source-scope")
        if relative.suffix.lower() in BINARY_SUFFIXES:
            report(relative, "compiled-or-archive-artifact")
        if relative.name.startswith(".env") and relative.name != ".env.example":
            report(relative, "environment-file")
        raw = blobs[relative] if blobs is not None else path.read_bytes()
        if relative.suffix.lower() in IMAGE_SUFFIXES:
            # PNG-based icons must not carry EXIF/XMP/text metadata in this
            # audited export. Image pixels and color profiles remain unchanged.
            for chunk in (b"eXIf", b"tEXt", b"zTXt", b"iTXt"):
                if chunk in raw:
                    report(relative, "image-metadata-needs-review")
                    break
            continue
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError:
            report(relative, "unrecognized-binary-source")
            continue
        for name, pattern in RULES.items():
            for match in pattern.finditer(text):
                report(relative, name, text.count("\n", 0, match.start()) + 1)
    return findings


def inspect_index(root: Path) -> list[dict]:
    """Inspect staged blobs, including data already redacted in the worktree."""
    if not (root / ".git").exists():
        return []
    reply = subprocess.run(["git", "-C", str(root), "ls-files", "--stage", "-z"], check=True, capture_output=True)
    findings, blobs = [], {}
    for record in reply.stdout.split(b"\0"):
        if not record:
            continue
        details, encoded = record.split(b"\t", 1)
        mode, oid, stage = details.decode("ascii").split()
        relative = Path(encoded.decode("utf-8"))
        if stage != "0" or mode not in ("100644", "100755"):
            findings.append({"file": relative.as_posix(), "line": 0, "rule": "unreviewed-index-entry"})
            continue
        item = subprocess.run(["git", "-C", str(root), "cat-file", "blob", oid], check=True, capture_output=True)
        blobs[relative] = item.stdout
    for finding in inspect(root, list(blobs), blobs):
        finding["view"] = "git-index"
        findings.append(finding)
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--tracked", action="store_true", help="inspect the Git index only, suitable for CI")
    args = parser.parse_args()
    root = args.root.resolve()
    try:
        paths = inventory(root, args.tracked)
        findings = inspect(root, paths)
        findings += inspect_index(root)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print("Source check could not complete: " + type(error).__name__, file=sys.stderr)
        return 2
    print(json.dumps({"files_checked": len(paths), "findings": findings}, indent=2))
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
