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
    YAML_CFLAGS= ZSTD_CFLAGS= VTERM_CFLAGS= JANSSON_CFLAGS= "$out/engine.a"
