#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
output="${1:?absolute output directory required}"
case "$output" in /*) ;; *) echo "Output must be absolute" >&2; exit 2 ;; esac
library="${PREMOTE_TAILNET_LIBRARY:?set PREMOTE_TAILNET_LIBRARY to the macOS networking archive}"
test -f "$library"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
sdk="$(xcrun --sdk macosx --show-sdk-path)"
mkdir -p "$output/cache"
swift=(xcrun --sdk macosx swiftc -sdk "$sdk" -target arm64-apple-macos14.0 -swift-version 5 -O -parse-as-library -module-cache-path "$output/cache")
shared=(macos/Security.swift macos/Pairing.swift macos/Vault.swift macos/EmbeddedTailnet.swift)
link=("$library" -lresolv -framework SystemConfiguration -framework CoreFoundation -framework Security)
"${swift[@]}" "${shared[@]}" tests/SecurityCheck.swift "${link[@]}" -o "$output/security-check"
"$output/security-check"
"${swift[@]}" "${shared[@]}" macos/CodexWindow.swift macos/DesktopSpace.swift tests/WindowRecoveryCheck.swift "${link[@]}" -o "$output/window-policy-check"
"$output/window-policy-check"
