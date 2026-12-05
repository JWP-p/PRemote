#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../tailnet"
output="${1:?absolute output directory required}"
target="${2:?macos-arm64, android-arm64, ios-arm64, ios-simulator-arm64, windows-arm64, or windows-amd64 required}"
case "$output" in /*) ;; *) exit 2 ;; esac
go="${PREMOTE_GO:-go}"
mkdir -p "$output"
upstream="$("$go" list -mod=readonly -m -f '{{.Dir}}' tailscale.com)"
test -n "$upstream"
build_dir="$(mktemp -d "$output/.tailnet-build.XXXXXX")"
trap 'rm -rf "$build_dir"' EXIT
python3 ../tools/tailnet-overlay.py "$upstream" "$build_dir/tailscale-source"
module_file="$build_dir/premote-build.mod"
cp go.mod "$module_file"
cp go.sum "$build_dir/premote-build.sum"
"$go" mod edit -modfile="$module_file" -replace "tailscale.com=$build_dir/tailscale-source"
tags="ts_omit_relayserver,ts_omit_logtail,ts_omit_ssh,ts_omit_taildrop,ts_omit_drive,ts_omit_capture,ts_omit_serve,ts_omit_webclient,ts_omit_advertiseexitnode,ts_omit_advertiseroutes,ts_omit_useexitnode,ts_omit_appconnectors,ts_omit_peerapiclient,ts_omit_peerapiserver,ts_omit_c2n,ts_omit_clientupdate,ts_omit_wakeonlan"
export GOARCH=arm64 CGO_ENABLED=1
link_flags="-s -w"
case "$target" in
  macos-arm64)
    export GOOS=darwin MACOSX_DEPLOYMENT_TARGET=14.0
    export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
    export SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
    export CC="$(xcrun --sdk macosx --find clang)"
    mode=c-archive
    library=libpremote_tailnet.a
    ;;
  android-arm64)
    export GOOS=android
    ndk="${PREMOTE_ANDROID_NDK:?set PREMOTE_ANDROID_NDK to the Android NDK directory}"
    export CC="$ndk/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android30-clang"
    test -x "$CC"
    mode=c-shared
    library=libpremote_tailnet.so
    link_flags="$link_flags -extldflags=-Wl,-z,max-page-size=16384"
    ;;
  ios-arm64|ios-simulator-arm64)
    export GOOS=ios
    export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
    sdk=iphoneos
    triple=arm64-apple-ios17.0
    if [ "$target" = ios-simulator-arm64 ]; then
      sdk=iphonesimulator
      triple=arm64-apple-ios17.0-simulator
    fi
    export SDKROOT="$(xcrun --sdk "$sdk" --show-sdk-path)"
    export CC="$(xcrun --sdk "$sdk" --find clang)"
    export CGO_CFLAGS="-target $triple -isysroot $SDKROOT"
    export CGO_LDFLAGS="-target $triple -isysroot $SDKROOT"
    mode=c-archive
    library=libpremote_tailnet.a
    ;;
  windows-arm64|windows-amd64)
    export GOOS=windows GOARCH="${target#windows-}"
    if [ "$GOARCH" = arm64 ]; then
      compiler=aarch64-w64-mingw32-clang
      default_ar=aarch64-w64-mingw32-ar
    else
      compiler=x86_64-w64-mingw32-gcc
      default_ar=x86_64-w64-mingw32-ar
    fi
    export CC="${PREMOTE_WINDOWS_CC:-$compiler}"
    archiver="$(command -v "${PREMOTE_WINDOWS_AR:-$default_ar}")"
    link_flags="$link_flags -extar=$archiver"
    mode=c-archive
    library=libpremote_tailnet.a
    ;;
  *) exit 2 ;;
esac
if [ "${PREMOTE_TAILNET_TEST:-0}" = 1 ]; then
  "$go" test -count=1 -timeout=90s -mod=readonly -modfile "$module_file" -tags "$tags" ./...
else
  "$go" build -mod=readonly -modfile "$module_file" -trimpath -tags "$tags" -buildmode="$mode" -ldflags "$link_flags" -o "$output/$library" .
  "$go" list -mod=readonly -modfile "$module_file" -deps -tags "$tags" -f '{{if .Module}}{{if not .Module.Main}}{{.Module.Path}}{{"\t"}}{{.Module.Version}}{{"\t"}}{{if .Module.Replace}}{{.Module.Replace.Dir}}{{else}}{{.Module.Dir}}{{end}}{{end}}{{end}}' . | sort -u > "$build_dir/modules.tsv"
  {
    printf 'Go standard library and runtime\n\n'
    cat "$("$go" env GOROOT)/LICENSE"
    while IFS=$'\t' read -r module version directory; do
      if [ -z "$module" ]; then continue; fi
      printf '\n\n%s %s\n\n' "$module" "$version"
      for notice in "$directory"/LICENSE* "$directory"/COPYING* "$directory"/NOTICE*; do
        if [ -f "$notice" ]; then cat "$notice"; fi
      done
    done < "$build_dir/modules.tsv"
  } > "$output/ThirdPartyNotices.txt"
  printf '%s\n' "$output/$library"
fi
