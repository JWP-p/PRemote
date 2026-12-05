#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."

version=8.30.1
case "$(uname -s)/$(uname -m)" in
  Darwin/arm64) platform=darwin_arm64; sha=b40ab0ae55c505963e365f271a8d3846efbc170aa17f2607f13df610a9aeb6a5 ;;
  Linux/x86_64) platform=linux_x64; sha=551f6fc83ea457d62a0d98237cbad105af8d557003051f41f3e7ca7b3f2470eb ;;
  Linux/aarch64|Linux/arm64) platform=linux_arm64; sha=e4a487ee7ccd7d3a7f7ec08657610aa3606637dab924210b3aee62570fb4b080 ;;
  *) echo "Use a supported host or run the pinned Gitleaks release manually with --redact=100." >&2; exit 2 ;;
esac

temporary="$(mktemp -d "${TMPDIR:-/tmp}/premote-secret-check.XXXXXX")"
trap 'rm -rf "$temporary"' EXIT
archive="gitleaks_${version}_${platform}.tar.gz"
curl --fail --silent --show-error --location --max-time 180 \
  "https://github.com/gitleaks/gitleaks/releases/download/v${version}/${archive}" \
  --output "$temporary/scanner.tar.gz"
python3 - "$temporary/scanner.tar.gz" "$sha" "$temporary" <<'PY'
import hashlib,sys,tarfile
from pathlib import Path
archive, expected, destination = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
if hashlib.sha256(archive.read_bytes()).hexdigest() != expected:
    raise SystemExit("Gitleaks archive checksum did not match")
with tarfile.open(archive) as source:
    item = next(entry for entry in source if entry.name == "gitleaks")
    if not item.isfile():
        raise SystemExit("Unexpected scanner archive entry")
    with source.extractfile(item) as data:
        (destination / "gitleaks").write_bytes(data.read())
    (destination / "gitleaks").chmod(0o700)
PY
"$temporary/gitleaks" dir . --no-banner --redact=100
git_root="$(git rev-parse --show-toplevel 2>/dev/null || true)"
if [ "$git_root" = "$(pwd -P)" ]; then
  "$temporary/gitleaks" git . --pre-commit --staged --no-banner --redact=100
  if git rev-parse --verify HEAD >/dev/null 2>&1; then
    "$temporary/gitleaks" git . --log-opts=--all --no-banner --redact=100
  fi
fi
