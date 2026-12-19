#!/usr/bin/env bash
# Builds AeroTube for Android (arm64-v8a, Android 10+; docs/DEVELOPMENT.md, Android) into build/android:
#   deps   the C/C++ libraries, statically, with vcpkg (android/vcpkg.json, android/triplets): ~1 h the first time
#   lib    libaerotube.so: the app's sources with the NDK (CMake + Ninja, ST_ANDROID)
#   apk    the APK around it, without Gradle: javac + d8 (the activity), aapt2 (manifest, icon), zipalign, apksigner
#          (the debug key, ~/.android/debug.keystore, made on first use) -> build/android/AeroTube-<config>.apk
#
# Usage: tools/build-android.sh [keygen|deps|lib|apk|all] [Debug|Release]  (default: all Debug)
#   keygen creates a 4096-bit release keystore at ~/.android/aerotube-release.jks (never in the repo) + .env
#   adb install -r build/android/AeroTube-debug.apk; adb logcat -s AeroTube
# Environment: ANDROID_HOME (default ~/Library/Android/sdk on macOS, ~/Android/Sdk on Linux), ANDROID_NDK_HOME
# (default: the newest NDK there), VCPKG_ROOT (default ~/vcpkg), JOBS (default: all cores).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
STEP="${1:-all}"
CONFIG="${2:-Debug}"
CONFIG_LC="$(printf '%s' "$CONFIG" | tr '[:upper:]' '[:lower:]')"
OS_NAME="$(uname -s)"
ARCH_NAME="$(uname -m)"

if [ -n "${ANDROID_HOME:-}" ]; then
    SDK="$ANDROID_HOME"
elif [ "$OS_NAME" = "Darwin" ] && [ -d "$HOME/Library/Android/sdk" ]; then
    SDK="$HOME/Library/Android/sdk"
else
    SDK="$HOME/Android/Sdk"
fi
NDK="${ANDROID_NDK_HOME:-$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -1 || true)}"
VCPKG="${VCPKG_ROOT:-$HOME/vcpkg}"
if [ -z "${JOBS:-}" ]; then
    if command -v nproc >/dev/null 2>&1; then
        JOBS="$(nproc)"
    elif [ "$OS_NAME" = "Darwin" ]; then
        JOBS="$(sysctl -n hw.ncpu)"
    else
        JOBS=4
    fi
fi

if [ "$OS_NAME" = "Darwin" ]; then
    HOST_TRIPLET=$([ "$ARCH_NAME" = "arm64" ] && echo "arm64-osx" || echo "x64-osx")
else
    HOST_TRIPLET=$([ "$ARCH_NAME" = "aarch64" ] && echo "arm64-linux" || echo "x64-linux")
fi

API=29
TARGET_API=35
OUT="$ROOT/build/android"
DEPS="$OUT/vcpkg/arm64-android"
LIBDIR="$OUT/lib-$CONFIG_LC"

die() { echo "build-android: $*" >&2; exit 1; }
require_ndk() {
    [ -d "$NDK" ] || die "no NDK (set ANDROID_NDK_HOME or install one with sdkmanager)"
    export ANDROID_NDK_HOME="$NDK"
}

keygen() {
    local ks="${ST_ANDROID_KEYSTORE:-$HOME/.android/aerotube-release.jks}"
    local alias="${ST_ANDROID_KEY_ALIAS:-aerotube}"
    local env_file="$HOME/.android/aerotube-release.env"
    if [ -f "$ks" ]; then
        echo "build-android: release keystore already exists at $ks"
        keytool -list -v -keystore "$ks" -alias "$alias" \
            $([ -n "${ST_ANDROID_KEY_PASS:-}" ] && printf '%s\n' -storepass "$ST_ANDROID_KEY_PASS" || true) 2>/dev/null \
            | grep -E 'Alias name|Owner|SHA256|Signature algorithm' || true
        return 0
    fi
    mkdir -p "$(dirname "$ks")"
    local pass="${ST_ANDROID_KEY_PASS:-$(python3 -c 'import secrets; print(secrets.token_urlsafe(24))')}"
    keytool -genkeypair \
        -keystore "$ks" -storetype PKCS12 \
        -alias "$alias" \
        -keyalg RSA -keysize 4096 \
        -sigalg SHA256withRSA \
        -validity 10000 \
        -dname "CN=Aaron Singh (AaronS), OU=AeroTube, O=AaronS, C=US" \
        -storepass "$pass" -keypass "$pass"
    chmod 600 "$ks"
    cat > "$env_file" <<EOF
# Auto-loaded by tools/build-android.sh for Release APK signing. Keep outside git!
export ST_ANDROID_KEYSTORE='$ks'
export ST_ANDROID_KEY_ALIAS='$alias'
export ST_ANDROID_KEY_PASS='$pass'
EOF
    chmod 600 "$env_file"
    echo "build-android: created 4096-bit release keystore: $ks"
    echo "build-android: saved signing environment file: $env_file (chmod 600)"
    keytool -list -v -keystore "$ks" -storepass "$pass" -alias "$alias" | grep -E 'Owner|SHA256|Signature algorithm|Valid from' || true
}

deps() {
    require_ndk
    [ -x "$VCPKG/vcpkg" ] || die "no vcpkg at $VCPKG (git clone https://github.com/microsoft/vcpkg && ./bootstrap-vcpkg.sh)"
    "$VCPKG/vcpkg" install --x-manifest-root="$ROOT/android" --x-install-root="$OUT/vcpkg" \
        --overlay-triplets="$ROOT/android/triplets" --triplet arm64-android --host-triplet "$HOST_TRIPLET"
}

lib() {
    require_ndk
    [ -d "$DEPS/lib" ] || die "no dependencies yet: tools/build-android.sh deps"
    # harfbuzz's and ICU's .pc files ask for -lc++: CMake would find the NDK's host libc++.so; the static one instead.
    # (the -U flags below: pkg-config is asked again on every configure, so a changed dependency is picked up)
    printf 'INPUT(-lc++_static -lc++abi)\n' > "$DEPS/lib/libc++.a"
    # Static libraries: pkg-config's --static flags (their private dependencies too), from vcpkg's .pc files only.
    local ccache_args=()
    if command -v ccache >/dev/null 2>&1; then
        ccache_args=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
    fi
    PKG_CONFIG_LIBDIR="$DEPS/lib/pkgconfig:$DEPS/share/pkgconfig" PKG_CONFIG_PATH="" \
    cmake -S "$ROOT" -B "$LIBDIR" -G Ninja \
        -DCMAKE_BUILD_TYPE="$CONFIG" \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-$API -DANDROID_STL=c++_static \
        -DCMAKE_FIND_ROOT_PATH="$DEPS" -DCMAKE_PREFIX_PATH="$DEPS" \
        -DPKG_CONFIG_ARGN=--static \
        "${ccache_args[@]}" \
        -DST_BUILD_TESTS=OFF -U 'pkgcfg_lib_*_c++' -U '__pkg_config_checked_*'
    cmake --build "$LIBDIR" -j "$JOBS" --target AeroTube
}

apk() {
    require_ndk
    local bt so stage keystore name llvm_strip
    bt="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
    local jar="$SDK/platforms/android-$TARGET_API/android.jar"
    [ -f "$jar" ] || jar="$(ls "$SDK"/platforms/*/android.jar | sort -V | tail -1)"
    so="$LIBDIR/bin/libaerotube.so"
    [ -f "$so" ] || die "no $so yet: tools/build-android.sh lib $CONFIG"
    stage="$OUT/apk-$CONFIG_LC"
    rm -rf "$stage"
    mkdir -p "$stage/classes" "$stage/res/mipmap-xxxhdpi" "$stage/res/mipmap-xxhdpi" "$stage/root/lib/arm64-v8a"

    # The activity.
    javac --release 17 -encoding UTF-8 -nowarn -classpath "$jar" -d "$stage/classes" \
        $(find "$ROOT/android/app/src/main/java" -name '*.java')
    "$bt/d8" --min-api $API --lib "$jar" --output "$stage/root" $(find "$stage/classes" -name '*.class')

    # Manifest and the launcher icon (the Linux package's renderings).
    cp "$ROOT/packaging/linux/icons/hicolor/256x256/apps/io.github.aarons.AeroTube.png" \
        "$stage/res/mipmap-xxxhdpi/ic_launcher.png"
    cp "$ROOT/packaging/linux/icons/hicolor/128x128/apps/io.github.aarons.AeroTube.png" \
        "$stage/res/mipmap-xxhdpi/ic_launcher.png"
    cp -r "$ROOT/android/app/src/main/res/." "$stage/res/"   # the app's own resources (xml/: the backup rules)
    "$bt/aapt2" compile --dir "$stage/res" -o "$stage/res.zip"
    local version
    version="$(sed -n 's/^project(AeroTube VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")"
    IFS=. read -r major minor patch <<< "$version"
    "$bt/aapt2" link -o "$stage/base.apk" -I "$jar" --manifest "$ROOT/android/app/src/main/AndroidManifest.xml" \
        --min-sdk-version $API --target-sdk-version $TARGET_API \
        $([ "$CONFIG_LC" = debug ] && echo --debug-mode) \
        --version-name "$version" --version-code $((major * 10000 + minor * 100 + patch)) \
        "$stage/res.zip"

    # The code: classes.dex and the native library (stored: the system maps it from the APK).
    # Without its debug info (Release: without any symbol); the unstripped one in $LIBDIR/bin resolves a crash's
    # addresses (ndk-stack -sym).
    local strip=--strip-debug
    [ "$CONFIG_LC" = debug ] || strip=--strip-all
    llvm_strip="$(ls "$NDK"/toolchains/llvm/prebuilt/*/bin/llvm-strip | head -n 1)"
    [ -x "$llvm_strip" ] || die "llvm-strip not found under $NDK/toolchains/llvm/prebuilt"
    "$llvm_strip" $strip -o "$stage/root/lib/arm64-v8a/libaerotube.so" "$so"
    (cd "$stage/root" && zip -q "$stage/base.apk" classes.dex && zip -q -0 "$stage/base.apk" lib/arm64-v8a/libaerotube.so)

    # Signing: Release builds use ST_ANDROID_KEYSTORE (or auto-load ~/.android/aerotube-release.env from `keygen`).
    local release_env="$HOME/.android/aerotube-release.env"
    if [ "$CONFIG_LC" != debug ] && [ -z "${ST_ANDROID_KEYSTORE:-}" ] && [ -f "$release_env" ]; then
        set -a
        # shellcheck disable=SC1090
        source "$release_env"
        set +a
    fi
    local ks_args
    if [ "$CONFIG_LC" != debug ] && [ -n "${ST_ANDROID_KEYSTORE:-}" ]; then
        [ -f "$ST_ANDROID_KEYSTORE" ] || die "no keystore at $ST_ANDROID_KEYSTORE; run tools/build-android.sh keygen"
        [ -n "${ST_ANDROID_KEY_PASS:-}" ] || die "ST_ANDROID_KEY_PASS is not set"
        ks_args=(--ks "$ST_ANDROID_KEYSTORE" --ks-key-alias "${ST_ANDROID_KEY_ALIAS:-aerotube}"
                 --ks-pass env:ST_ANDROID_KEY_PASS --key-pass env:ST_ANDROID_KEY_PASS)
    else
        keystore="$HOME/.android/debug.keystore"
        if [ ! -f "$keystore" ]; then
            mkdir -p "$HOME/.android"
            keytool -genkeypair -keystore "$keystore" -storepass android -keypass android -alias androiddebugkey \
                -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
        fi
        [ "$CONFIG_LC" = debug ] || echo "build-android: no ST_ANDROID_KEYSTORE: signed with the debug key (not for sharing)" >&2
        ks_args=(--ks "$keystore" --ks-pass pass:android --key-pass pass:android)
    fi
    name="$OUT/AeroTube-$CONFIG_LC.apk"
    "$bt/zipalign" -f -P 16 4 "$stage/base.apk" "$stage/aligned.apk"
    "$bt/apksigner" sign "${ks_args[@]}" \
        --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
        --out "$name" "$stage/aligned.apk"
    "$bt/apksigner" verify --verbose --print-certs "$name"
    if command -v sha256sum >/dev/null 2>&1; then
        (cd "$OUT" && sha256sum "$(basename "$name")" > "$(basename "$name").sha256")
    elif command -v shasum >/dev/null 2>&1; then
        (cd "$OUT" && shasum -a 256 "$(basename "$name")" > "$(basename "$name").sha256")
    fi
    echo "build-android: $name"
}

case "$STEP" in
keygen) keygen ;;
deps) deps ;;
lib) lib ;;
apk) apk ;;
all) deps && lib && apk ;;
*) die "unknown step $STEP (keygen, deps, lib, apk, all)" ;;
esac
