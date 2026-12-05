#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
output="$1"
case "$output" in /*) ;; *) exit 2 ;; esac
test -n "$PREMOTE_ANDROID_SDK"
test -n "$PREMOTE_KEYSTORE"
test -n "$PREMOTE_KEY_PASSWORD_FILE"
tailnet="${PREMOTE_TAILNET_LIBRARY:?set PREMOTE_TAILNET_LIBRARY to the Android build-tailnet output}"
test -f "$tailnet"
sdk="$PREMOTE_ANDROID_SDK"
export JAVA_HOME="${JAVA_HOME:-$sdk/java/amazon-corretto-17.jdk/Contents/Home}"
platform="$sdk/platform-35_r02/android-35/android.jar"
tools="$sdk/build-tools_r35.0.1_macosx/android-15"
mkdir -p "$output/obj/classes" "$output/obj/dex" "$output/obj/gen"
obj="$output/obj"
java_deps="${PREMOTE_ANDROID_JAVA_LIBS:-$sdk/java-libs}"
python3 tools/fetch-android-deps.py "$java_deps" --verify
deps=( "$java_deps"/*.jar )
classpath="$platform"
for dependency in "${deps[@]}"; do classpath="$classpath:$dependency"; done
"$tools/aapt2" compile --dir android/src/main/res -o "$obj/resources.zip"
mkdir -p "$obj/assets"
cp "$(dirname "$tailnet")/ThirdPartyNotices.txt" "$obj/assets/ThirdPartyNotices.txt"
cat android/ThirdPartyNotices.txt >> "$obj/assets/ThirdPartyNotices.txt"
for dependency in "${deps[@]}"; do
  python3 - "$dependency" "$obj/assets/ThirdPartyNotices.txt" <<'PYNOTICE'
import sys,zipfile
with zipfile.ZipFile(sys.argv[1]) as archive, open(sys.argv[2], 'ab') as output:
    for name in archive.namelist():
        if name.rsplit('/', 1)[-1].upper().split('.')[0] in {'NOTICE','LICENSE','COPYING'}:
            output.write(('\n\n'+name+'\n').encode())
            output.write(archive.read(name))
PYNOTICE
done
"$tools/aapt2" link -I "$platform" -A "$obj/assets" -o "$obj/resources.apk" --java "$obj/gen" --manifest android/src/main/AndroidManifest.xml "$obj/resources.zip"
"$JAVA_HOME/bin/javac" -proc:none --release 17 -encoding UTF-8 -cp "$classpath" -d "$obj/classes" android/src/main/java/app/premote/android/*.java "$obj/gen/app/premote/android/R.java"
"$JAVA_HOME/bin/jar" cf "$obj/classes.jar" -C "$obj/classes" .
"$tools/d8" --min-api 30 --lib "$platform" --output "$obj/dex" "$obj/classes.jar" "${deps[@]}"
cp "$obj/resources.apk" "$obj/packed.apk"
(cd "$obj/dex" && zip -q "$obj/packed.apk" classes*.dex)
mkdir -p "$obj/native/lib/arm64-v8a"
cp "$tailnet" "$obj/native/lib/arm64-v8a/libpremote_tailnet.so"
(cd "$obj/native" && zip -q -9 "$obj/packed.apk" lib/arm64-v8a/libpremote_tailnet.so)
"$tools/zipalign" -f -P 16 4 "$obj/packed.apk" "$obj/aligned.apk"
"$tools/apksigner" sign --ks "$PREMOTE_KEYSTORE" --ks-key-alias premote --ks-pass "file:$PREMOTE_KEY_PASSWORD_FILE" --out "$output/PRemote.apk" "$obj/aligned.apk"
"$tools/apksigner" verify "$output/PRemote.apk"
"$tools/aapt" dump badging "$output/PRemote.apk" | head -n 1
