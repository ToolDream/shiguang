#!/usr/bin/env bash
# Offline arm64 package using the installed SDK/NDK. Never signs or installs.
set -euo pipefail
export GOTOOLCHAIN=local
root=$(cd "$(dirname "$0")/.." && pwd)
sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}
bt=${ANDROID_BUILD_TOOLS:-$sdk/build-tools/36.0.0}
ndk=${ANDROID_NDK_HOME:-$sdk/ndk/28.2.13676358}
platform=${ANDROID_JAR:-$sdk/platforms/android-36/android.jar}
case $(uname -s) in Darwin) host=darwin-x86_64;;Linux) host=linux-x86_64;;*) echo "Use Linux or macOS SDK tools" >&2;exit 1;;esac
cc=$ndk/toolchains/llvm/prebuilt/$host/bin/aarch64-linux-android26-clang
[[ -x $cc && -x $bt/aapt2 && -f $platform ]]
work=$(mktemp -d);trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work"/{lib/arm64-v8a,classes,dex} "$root/build"
(cd "$root/sharing" && CGO_ENABLED=1 GOOS=android GOARCH=arm64 CC="$cc" go build -trimpath -ldflags='-s -w' -buildmode=c-shared -o "$work/lib/arm64-v8a/libsharing.so" ./native)
app=$root/clients/android
"$bt/aapt2" compile --dir "$app/res" -o "$work/res.zip"
"$bt/aapt2" link -I "$platform" --manifest "$app/AndroidManifest.xml" -o "$work/base.apk" "$work/res.zip"
javac -encoding UTF-8 --release 8 -classpath "$platform" -d "$work/classes" "$app"/java/org/shiguang/share/*.java
jar cf "$work/app.jar" -C "$work/classes" .
"$bt/d8" --lib "$platform" --min-api 26 --output "$work/dex" "$work/app.jar"
(cd "$work/dex" && zip -q -0 "$work/base.apk" classes.dex)
(cd "$work" && zip -q -0 base.apk lib/arm64-v8a/libsharing.so)
out=${ANDROID_APK_OUT:-$root/build/shiguang-android-arm64-unsigned.apk}
"$bt/zipalign" -f -P 16 4 "$work/base.apk" "$out"
ANDROID_READELF="$ndk/toolchains/llvm/prebuilt/$host/bin/llvm-readelf" ANDROID_BUILD_TOOLS="$bt" bash "$root/tests/sharing_android_package.sh" "$out"
printf '未签名 Android APK: %s\n' "$out"
