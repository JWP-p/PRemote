#!/usr/bin/env python3
"""Download or verify the exact Java dependencies declared for the Android build."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
from urllib.parse import urlparse
import urllib.request


def verify(directory, dependencies):
    expected = {entry["filename"] for entry in dependencies}
    actual = {path.name for path in directory.glob("*.jar")}
    if actual != expected:
        raise ValueError("Java dependency directory must contain exactly the declared JAR files")
    for entry in dependencies:
        path = directory / entry["filename"]
        if path.is_symlink() or not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != entry["sha256"]:
            raise ValueError("Java dependency checksum failed: " + entry["filename"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    manifest = Path(__file__).resolve().parent.parent / "android/dependencies.json"
    dependencies = json.loads(manifest.read_text())["dependencies"]
    for entry in dependencies:
        name = entry["filename"]
        url = urlparse(entry["url"])
        if (Path(name).name != name or not name.endswith(".jar")
                or url.scheme != "https" or url.hostname != "repo.maven.apache.org"
                or url.username is not None or url.password is not None or url.query or url.fragment
                or re.fullmatch(r"[a-f0-9]{64}", entry["sha256"]) is None):
            raise ValueError("Invalid Java dependency manifest")
    if not args.verify:
        args.directory.mkdir(parents=True, exist_ok=True)
        for entry in dependencies:
            path = args.directory / entry["filename"]
            if path.exists():
                if path.is_symlink() or hashlib.sha256(path.read_bytes()).hexdigest() != entry["sha256"]:
                    raise ValueError("Refusing to replace an unexpected dependency file")
                continue
            with urllib.request.urlopen(entry["url"], timeout=60) as response:
                data = response.read(16 * 1024 * 1024 + 1)
            if len(data) > 16 * 1024 * 1024 or hashlib.sha256(data).hexdigest() != entry["sha256"]:
                raise ValueError("Downloaded Java dependency checksum did not match")
            with path.open("xb") as output:
                output.write(data)
    verify(args.directory, dependencies)
    print("Verified " + str(len(dependencies)) + " pinned Android Java dependencies.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError) as problem:
        print(str(problem), file=sys.stderr)
        sys.exit(1)
