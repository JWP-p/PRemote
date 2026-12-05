#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
output="$1"
case "$output" in /*) ;; *) exit 2 ;; esac
if [ -z "$DEVELOPER_DIR" ]; then export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer; fi
sdk="$(xcrun --sdk macosx --show-sdk-path)"
app="$output/PRemote.app"
cache="$output/swift-cache"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources" "$app/Contents/Library/LaunchAgents" "$cache"
swift=(xcrun --sdk macosx swiftc -sdk "$sdk" -target arm64-apple-macos14.0 -swift-version 5 -module-cache-path "$cache" -O -parse-as-library)
tailnet="${PREMOTE_TAILNET_LIBRARY:?set PREMOTE_TAILNET_LIBRARY to the macOS build-tailnet output}"
test -f "$tailnet"
"${swift[@]}" macos/*.swift "$tailnet" -Xlinker -dead_strip -lresolv -framework SystemConfiguration -framework CoreFoundation -framework Security -o "$app/Contents/MacOS/PRemote"
/usr/bin/strip -S -x "$app/Contents/MacOS/PRemote"
"${swift[@]}" macos/Watchdog/main.swift -o "$app/Contents/MacOS/PRemoteWatchdog"
cp macos/Info.plist "$app/Contents/Info.plist"
install -m 0755 tools/premote-adb "$app/Contents/Resources/premote-adb"
install -m 0644 tools/premote-cellular.py "$app/Contents/Resources/premote-cellular.py"
install -m 0644 tools/premote-phone.py "$app/Contents/Resources/premote-phone.py"
install -m 0644 tools/premote-usb-watch.py "$app/Contents/Resources/premote-usb-watch.py"
if [ -d macos/Resources ]; then cp -R macos/Resources/. "$app/Contents/Resources/"; fi
cp "$(dirname "$tailnet")/ThirdPartyNotices.txt" "$app/Contents/Resources/ThirdPartyNotices.txt"
cp macos/Watchdog/app.premote.mac.watchdog.plist "$app/Contents/Library/LaunchAgents/"
identity="$PREMOTE_SIGN_IDENTITY"
if [ -z "$identity" ]; then identity=-; fi
codesign --sign "$identity" --force "$app/Contents/MacOS/PRemoteWatchdog"
codesign --sign "$identity" --force "$app"
codesign --verify --strict --deep "$app"
printf '%s\n' "$app"
