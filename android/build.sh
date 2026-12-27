#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu
# Run from the repository root. No Gradle, network access or SDK auto-install.
: "${ANDROID_HOME:?Set ANDROID_HOME to the Android SDK}"
exe=${1:-build/matrix/android-arm64/bin/snajpagent}
version=${2:-$(git describe --tags --always --dirty)}
tools=$ANDROID_HOME/build-tools/36.0.0
jar=$ANDROID_HOME/platforms/android-36/android.jar
out=build/android
umask 077
mkdir -p "$out"
work=$(mktemp -d "$out/stage.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/classes" "$work/lib/arm64-v8a"
cp "$exe" "$work/lib/arm64-v8a/libsnajpagent.so"
"$tools/aapt2" compile --dir android/res -o "$work/res.zip"
"$tools/aapt2" link -I "$jar" --manifest android/AndroidManifest.xml --java "$work" \
    --version-code 1 --version-name "$version" -o "$work/base.apk" "$work/res.zip"
javac -encoding UTF-8 --release 11 -cp "$jar" -d "$work/classes" \
    "$work/org/snajpagent/terminal/R.java" android/src/*.java
"$tools/d8" --min-api 28 --lib "$jar" --output "$work" \
    "$work"/classes/org/snajpagent/terminal/*.class
(cd "$work" && zip -q -0 base.apk classes.dex lib/arm64-v8a/libsnajpagent.so)
"$tools/zipalign" -P 16 -f 4 "$work/base.apk" "$work/aligned.apk"
# A local test identity only. Keep the key outside the checkout and reuse it for upgrades.
key=${ANDROID_USER_HOME:-$HOME/.android}/snajpagent-test.p12
if [ ! -e "$key" ]; then
    mkdir -p "$(dirname "$key")"
    keytool -genkeypair -keystore "$key" -storetype PKCS12 -storepass android \
        -alias test -dname 'CN=snajpagent local test' -validity 3650 -keyalg RSA -keysize 3072
fi
"$tools/apksigner" sign --ks "$key" --ks-pass pass:android --out "$work/app.apk" "$work/aligned.apk"
"$tools/apksigner" verify --verbose "$work/app.apk"
"$tools/zipalign" -P 16 -c 4 "$work/app.apk"
mv "$work/app.apk" "$out/snajpagent.apk"
