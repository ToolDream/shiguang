#!/usr/bin/env bash
set -euo pipefail
apk=${1:?unsigned or signed APK}
bt=${ANDROID_BUILD_TOOLS:?path to SDK build-tools}
info=$("$bt/aapt" dump badging "$apk")
grep -Fq "launchable-activity: name='org.shiguang.share.InboxActivity'" <<<"$info"
grep -Fq "native-code: 'arm64-v8a'" <<<"$info"
! grep -Eq 'READ_EXTERNAL_STORAGE|MANAGE_EXTERNAL_STORAGE|FOREGROUND_SERVICE' <<<"$info" || exit 1
"$bt/aapt" dump xmltree "$apk" AndroidManifest.xml | grep -F "android.intent.action.SEND" >/dev/null
unzip -tq "$apk"
"$bt/zipalign" -c -P 16 4 "$apk"
work=$(mktemp -d);trap 'rm -r "$work"' EXIT
unzip -p "$apk" lib/arm64-v8a/libsharing.so >"$work/libsharing.so"
"${ANDROID_READELF:-readelf}" --dyn-syms --wide "$work/libsharing.so" >"$work/symbols"
grep -q " SGMobileNative$" "$work/symbols"
grep -q " SGState$" "$work/symbols"
grep -q " SGControl$" "$work/symbols"
grep -q " SGMobileChoose$" "$work/symbols"
grep -q " SGMobileSubmitFD$" "$work/symbols"
for method in openNative state control suspendNetwork resumeNetwork closePanel enabled networks capture choose submit; do
    grep -q "Java_org_shiguang_share_InboxActivity_${method}$" "$work/symbols"
done
unzip -p "$apk" classes.dex >"$work/classes.dex"
"$bt/dexdump" -d "$work/classes.dex" >"$work/dexdump"
! grep -Fq 'Landroid/webkit/WebView;' "$work/dexdump" || { echo "Android product UI must not embed WebView" >&2; exit 1; }
for contract in 'android.intent.action.OPEN_DOCUMENT_TREE' 'createDocument' 'renameDocument' 'deleteDocument' 'android.intent.action.SEND' 'openOutputStream' 'onActivityResult' 'android.intent.action.OPEN_DOCUMENT' 'android.provider.action.PICK_IMAGES' 'getPrimaryClip' 'openInputStream' 'onNewIntent' 'openAssetFileDescriptor' 'detachFd' 'createInputStream'; do
    grep -Fq "$contract" "$work/dexdump"
done
echo "Android DEX: native Transfer UI (no WebView), system document picker, share and result/write paths present (not runtime UI)"
echo "Android JNI: all Activity native methods exported"
echo "Android package: launcher, arm64 engine, restricted permissions, zip integrity/alignment passed"
