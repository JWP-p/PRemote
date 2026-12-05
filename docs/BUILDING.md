# Building PRemote

The supplied scripts build on macOS. macOS and Android target ARM64; Windows targets Intel/AMD x86-64. All output arguments must be absolute directories. Keep build products and signing files outside the source export or in ignored local directories.

## Shared networking library

Use Go 1.27.4 or a compatible newer toolchain, Python 3, and the C compiler/SDK for the target. The library pins Tailscale and other Go dependencies in `tailnet/go.mod` and `go.sum`. The build script copies and patches that exact Tailscale source into a temporary directory and builds it with `-trimpath`. It does not modify the module-cache copy.

```sh
export PREMOTE_GO="$(command -v go)"
bash tools/build-tailnet.sh "$(pwd)/out/mac-native" macos-arm64
bash tools/build-tailnet.sh "$(pwd)/out/windows-native" windows-amd64
export PREMOTE_ANDROID_NDK="/absolute/path/to/android-ndk"
bash tools/build-tailnet.sh "$(pwd)/out/android-native" android-arm64
```

Windows networking needs a matching MinGW cross C compiler and archiver. `PREMOTE_WINDOWS_CC` and `PREMOTE_WINDOWS_AR` can override their detected commands. Android needs an NDK with the macOS host toolchain and Android API 30 support. The scripts generate `ThirdPartyNotices.txt` with the library; preserve it next to the library.

## macOS application

Xcode with the macOS SDK and Swift compiler is required. `DEVELOPER_DIR` can select the Xcode installation. The current build targets Apple Silicon/macOS 14.

```sh
export PREMOTE_TAILNET_LIBRARY="$(pwd)/out/mac-native/libpremote_tailnet.a"
export PREMOTE_SIGN_IDENTITY=-
bash tools/build-macos.sh "$(pwd)/out/macos"
```

`-` selects ad-hoc signing for local development. A distributed Developer ID build needs the distributor's own signing identity and any notarization work separately; neither a developer identity nor a certificate/private key is provided in this repository. Signing an app does not grant screen-recording or Accessibility permission, and this build command does not install or launch the app.

## Windows application

Use an x86-64 MinGW C++ compiler with C++20, Windows Graphics Capture/WinRT, Media Foundation and UI Automation headers/libraries. Resource compilation needs the matching `windres` command. The supplied build produces a GUI host and a standalone native console companion, both x86-64.

```sh
export PREMOTE_TAILNET_LIBRARY="$(pwd)/out/windows-native/libpremote_tailnet.a"
bash tools/build-windows.sh "$(pwd)/out/windows" x64
```

Run `PRemote-x64.exe` on a supported Intel/AMD Windows machine. Keep `PRemote-Tools.exe` and the generated dependency notices alongside it. Windows N/KN installations may need their OS Media Feature Pack. An Authenticode signing identity for distributing PRemote itself is not included.

## Android application

Install JDK 17, the Android 35 platform (`platform-35_r02`), build tools 35.0.1 for macOS and a compatible NDK. `PREMOTE_ANDROID_SDK` currently uses this extracted SDK layout:

```text
SDK_ROOT/
  platform-35_r02/android-35/android.jar
  build-tools_r35.0.1_macosx/android-15/
```

Java libraries are declared with exact versions and SHA-256 values in `android/dependencies.json`. Fetch them into a dedicated directory; the build refuses missing, changed or extra JARs rather than silently loading a different dependency set.

```sh
python3 tools/fetch-android-deps.py "$(pwd)/out/android-java-deps"
export PREMOTE_ANDROID_JAVA_LIBS="$(pwd)/out/android-java-deps"
export JAVA_HOME="/absolute/path/to/jdk17/Contents/Home"
export PREMOTE_ANDROID_SDK="/absolute/path/to/SDK_ROOT"
export PREMOTE_TAILNET_LIBRARY="$(pwd)/out/android-native/libpremote_tailnet.so"
export PREMOTE_KEYSTORE="/absolute/path/outside/repository/release.p12"
export PREMOTE_KEY_PASSWORD_FILE="/absolute/path/outside/repository/signing-password"
bash tools/build-android.sh "$(pwd)/out/android"
```

Create the signing keystore yourself with alias `premote`. Supply passwords through local files/environment configuration, not committed source or command-line literal passwords. The script builds an ARM64 APK, aligns its native library for 16 KiB pages, signs it and verifies the signature. Updating an installed app requires the same signing identity as that installed app; a newly generated key cannot overwrite an unrelated distributor's build.

## Local simulated checks

These checks do not install apps, read live pairing credentials or automate a real remote-control session:

```sh
python3 -m unittest discover -s tests -p 'test_*.py'
c++ -std=c++20 -O2 tests/WindowsProtocolCheck.cpp -o /tmp/premote-protocol-check
/tmp/premote-protocol-check
c++ -std=c++20 -O2 tests/PublisherPolicyCheck.cpp -o /tmp/premote-publisher-check
/tmp/premote-publisher-check
PREMOTE_TAILNET_TEST=1 bash tools/build-tailnet.sh "$(pwd)/out/protocol-tests" macos-arm64
```

Swift authentication checks can link `macos/Security.swift`, `macos/Pairing.swift`, `macos/Vault.swift`, `macos/EmbeddedTailnet.swift` and `tests/SecurityCheck.swift` with the macOS native library. `tests/WindowRecoveryCheck.swift` covers native window-recovery policy helpers and needs the corresponding macOS source modules/frameworks. Platform UI/capture behavior still requires separate real-device validation.

Use the wrapper to keep the compiler and SDK from the same Xcode installation:

```sh
export PREMOTE_TAILNET_LIBRARY="$(pwd)/out/mac-native/libpremote_tailnet.a"
bash tools/check-macos-security.sh "$(pwd)/out/mac-security-tests"
```

The wrapper runs synthetic cryptography and window-policy checks. It does not load the live device vault or capture/control actual windows.
