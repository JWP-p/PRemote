#!/bin/bash
set -eo pipefail
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
cd "$(dirname "$0")/.."
output="${1:-/private/tmp/premote-win-build}"
case "$output" in /*) ;; *) echo "Output directory must be an absolute path" >&2; exit 2 ;; esac

architecture="${2:-x64}"
runtime_flags=()
case "$architecture" in
  arm64)
    triple=aarch64-w64-mingw32
    compiler="$triple-clang++"
    native_target=windows-arm64
    ;;
  x64)
    triple=x86_64-w64-mingw32
    compiler="$triple-g++"
    native_target=windows-amd64
    runtime_flags=(-static-libgcc -static-libstdc++)
    ;;
  *) echo "Specify arm64 or x64" >&2; exit 2 ;;
esac
CXX="${CXX:-$compiler}"
WINDRES="${WINDRES:-$triple-windres}"
OBJDUMP="${OBJDUMP:-$triple-objdump}"
binary="$output/PRemote-$architecture.exe"

mkdir -p "$output"

library="${PREMOTE_TAILNET_LIBRARY:-$output/$native_target/libpremote_tailnet.a}"
if [ -z "$PREMOTE_TAILNET_LIBRARY" ]; then
  bash tools/build-tailnet.sh "$output/$native_target" "$native_target"
fi
test -f "$library"
libdir="$(dirname "$library")"
test -f "$libdir/libpremote_tailnet.h"
test -f "$libdir/ThirdPartyNotices.txt"

"$WINDRES" -I windows/Resources windows/Resources/premote.rc -O coff -o "$output/premote_res.o"

"$CXX" -O2 -std=c++20 -Wall -Wextra -Wno-unused-parameter \
  -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 \
  -I windows/src -I windows/Resources -I "$libdir" \
  windows/src/crypto_win.cpp \
  windows/src/vault_win.cpp \
  windows/src/transport_win.cpp \
  windows/src/codex_window_win.cpp \
  windows/src/capture_win.cpp \
  windows/src/window_capture_win.cpp \
  windows/src/desktop_actions_win.cpp \
  windows/src/host_win.cpp \
  windows/src/panel_win.cpp \
  windows/src/main.cpp \
  "$output/premote_res.o" \
  -o "$binary" \
  -mwindows -municode \
  -static "${runtime_flags[@]}" \
  "$library" \
  -liphlpapi -lbcrypt -lcrypt32 -lwintrust -lntdll -luserenv -lws2_32 -ldbghelp -lsynchronization \
  -lmfplat -lmfuuid -lmf -lstrmiids -ld3d11 -ldxgi -lruntimeobject \
  -ldwmapi -lgdiplus -lole32 -loleaut32 -luuid -lshlwapi \
  -lshell32 -lwtsapi32 -luser32 -lgdi32 -ladvapi32

cp "$libdir/ThirdPartyNotices.txt" "$output/ThirdPartyNotices.txt"
cat windows/RuntimeNotices.txt >> "$output/ThirdPartyNotices.txt"
(
  cd tailnet
  GOOS=windows GOARCH="${native_target#windows-}" CGO_ENABLED=0 \
    "${PREMOTE_GO:-go}" build -mod=readonly -trimpath -ldflags '-s -w' \
    -o "$output/PRemote-Tools.exe" ./cmd/premote-tools
)
cp windows/README.md "$output/README.md"
file "$binary"
"$OBJDUMP" -p "$binary" | sed -n '/DLL [Nn]ame:/p'
printf '%s\n' "$binary"
