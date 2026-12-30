#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/.."
sdk=${1:?expected iphoneos or iphonesimulator}
case $sdk in
    iphoneos) target=arm64-apple-ios16.0;;
    iphonesimulator) target=arm64-apple-ios16.0-simulator;;
    *) exit 2;;
esac
out=build/ios/$sdk
prefix="$PWD/$out/deps"
export SDKROOT=$(xcrun --sdk "$sdk" --show-sdk-path)
if [[ ! -f $prefix/cacert.pem ]]; then ios/deps.sh "$sdk"; fi
flags=(-target "$target" -isysroot "$SDKROOT" -I"$prefix/include")
make -f ios/Engine.mk -j4 IOS_BUILD="$out" CC="$(xcrun --sdk "$sdk" -f clang)" \
    CFLAGS="-std=c11 -Os -g -Wall -Wextra -Wpedantic -Werror ${flags[*]}" \
    WITH_TLS=1 TLS_CFLAGS= TLS_LIBS= YAML_CFLAGS= ZSTD_CFLAGS= VTERM_CFLAGS= JANSSON_CFLAGS= "$out/engine.a"

# Generate a regular Xcode project so the operator's own team can provision it.
if [[ ! -x build/ios/xcodegen/bin/xcodegen ]]; then
    curl -fsSL --retry 3 https://github.com/yonaskolb/XcodeGen/releases/download/2.49.1/xcodegen.zip \
        -o build/ios/xcodegen.zip
    echo '85a9fc411a8d0c1679093b9cd56f6cc4d6b360758eb8a0819cc730e10730f63b  build/ios/xcodegen.zip' | shasum -a 256 -c -
    unzip -oq build/ios/xcodegen.zip -d build/ios
fi
cp COPYING COPYING.UNICODE LICENSE_SCOPE "$prefix/notices/"
git rev-parse HEAD >"$prefix/notices/revision.txt"
export IOS_VERSION=$(git describe --tags --abbrev=0 HEAD | cut -d- -f1)
export IOS_NUMBER=$(git rev-list --count HEAD)
export IOS_SDK=$sdk
build/ios/xcodegen/bin/xcodegen generate --spec ios/project.yml
unset SDKROOT
args=(-project ios/snajpagent.xcodeproj -scheme snajpagent -configuration Release -derivedDataPath "$PWD/$out/DerivedData")
if [[ $sdk == iphoneos ]]; then
    destination='generic/platform=iOS'
    signing=(CODE_SIGNING_ALLOWED=NO)
    if [[ -n ${IOS_TEAM:-} ]]; then
        signing=(DEVELOPMENT_TEAM="$IOS_TEAM" -allowProvisioningUpdates)
    fi
else
    destination='generic/platform=iOS Simulator'
    signing=(CODE_SIGN_IDENTITY=-)
fi
xcodebuild "${args[@]}" -destination "$destination" "${signing[@]}" build
app="$out/DerivedData/Build/Products/Release-$sdk/snajpagent.app"
test -s "$app/cacert.pem"
test -s "$app/notices/revision.txt"
if [[ $sdk == iphonesimulator || -n ${IOS_TEAM:-} ]]; then codesign --verify --strict "$app"; fi
ditto -c -k --keepParent "$app" "$out/snajpagent-$sdk.zip"
(cd "$out"; shasum -a 256 "snajpagent-$sdk.zip" > SHA256SUMS)
