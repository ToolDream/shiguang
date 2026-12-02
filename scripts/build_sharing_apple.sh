#!/usr/bin/env bash
# Build the platform-specific Go archive, then let Xcode package the native app.
set -euo pipefail
export GOTOOLCHAIN=local
root=$(cd "$(dirname "$0")/.." && pwd)
sdk=${1:?macosx, iphoneos, or iphonesimulator};shift
arch=${ARCH:-$(uname -m)}
case "$sdk" in
 macosx) target=ShiguangMac;os=darwin;min=-mmacosx-version-min=13.0;;
 iphoneos) target=ShiguangInbox;os=ios;arch=arm64;min=-miphoneos-version-min=16.0;;
 iphonesimulator) target=ShiguangInbox;os=ios;min=-mios-simulator-version-min=16.0;;
 *) exit 2;;
esac
case "$arch" in arm64) goarch=arm64;;x86_64) goarch=amd64;;*) exit 2;;esac
SDKROOT=$(xcrun --sdk "$sdk" --show-sdk-path)
export SDKROOT
compiler=$(xcrun --sdk "$sdk" -f clang)
work=$(mktemp -d);trap 'rm -rf -- "$work"' EXIT
cat >"$work/cc" <<WRAP
#!/bin/sh
exec "$compiler" -isysroot "$SDKROOT" -arch "$arch" "$min" "\$@"
WRAP
chmod +x "$work/cc"
out=$root/build/apple-$sdk;mkdir -p "$out"
(cd "$root/sharing" && CGO_ENABLED=1 GOOS="$os" GOARCH="$goarch" CC="$work/cc" go build -trimpath -tags netgo,osusergo -buildmode=c-archive -o "$out/libsharing.a" ./native)
xcodebuild -project "$root/clients/apple/Shiguang.xcodeproj" -target "$target" -configuration Release -sdk "$sdk" "ARCHS=$arch" "CONFIGURATION_BUILD_DIR=$out" "OBJROOT=$out/obj" "$@" build
app="$out/$target.app"
check_binary() {
    test -s "$1" && test -x "$1" || { echo "缺少可执行产品: $1" >&2; return 1; }
    xcrun lipo "$1" -verify_arch "$arch"
}
plist_value() { /usr/libexec/PlistBuddy -c "Print :$2" "$1/Info.plist"; }
if [[ $sdk == macosx ]]; then
    check_binary "$app/Contents/MacOS/$target"
else
    ext="$app/PlugIns/ShiguangImport.appex"
    check_binary "$app/$target"
    check_binary "$ext/ShiguangImport"
    test "$(plist_value "$ext" NSExtension:NSExtensionPointIdentifier)" = com.apple.share-services
    group=$(plist_value "$app" SGImportGroup)
    [[ $group == group.?* ]]
    test "$group" = "$(plist_value "$ext" SGImportGroup)"
fi
printf '应用包: %s\n' "$app"
