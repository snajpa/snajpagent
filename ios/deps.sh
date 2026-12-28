#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Cross-compile the lean engine dependencies using only the selected Apple SDK.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
sdk=${1:?expected iphoneos or iphonesimulator}
case $sdk in iphoneos|iphonesimulator) ;; *) exit 2;; esac
prefix="$root/build/ios/$sdk/deps"
cache="$root/build/ios/downloads"
mkdir -p "$prefix/notices" "$cache"
export SDKROOT=$(xcrun --sdk "$sdk" --show-sdk-path)
export MACOSX_DEPLOYMENT_TARGET=
unset PKG_CONFIG_PATH CFLAGS LDFLAGS CPPFLAGS CPATH LIBRARY_PATH
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
work=$(mktemp -d "$root/build/ios/$sdk/sources.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
fetch() {
    local url=$1 file="$cache/${1##*/}"
    if [[ ! -f $file ]]; then
        curl --proto '=https' --proto-redir '=https' -fLsS --retry 3 -o "$file.$$" "$url"
        mv "$file.$$" "$file"
    fi
    echo "$2  $file" | shasum -a 256 -c -
}
extract() {
    fetch "$1" "$2"
    mkdir "$3"
    tar -xf "$cache/${1##*/}" -C "$3" --strip-components=1
    cp "$3/$4" "$prefix/notices/$3.txt"
}
compile() {
    local src=$1
    shift
    cmake -S "$src" -B obj -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$SDKROOT" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_PREFIX_PATH="$prefix" \
        -DCMAKE_FIND_ROOT_PATH="$prefix;$SDKROOT" -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY \
        -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
        -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_BUILD_TYPE=MinSizeRel -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF "$@"
    cmake --build obj --parallel 4
    cmake --install obj
    rm -rf obj
}
extract https://github.com/akheron/jansson/releases/download/v2.14.1/jansson-2.14.1.tar.gz \
    2521cd51a9641d7a4e457f7215a4cd5bb176f690bc11715ddeec483e85d9e2b3 jansson LICENSE
compile jansson -DJANSSON_BUILD_DOCS=OFF -DJANSSON_WITHOUT_TESTS=ON -DJANSSON_EXAMPLES=OFF
extract https://codeload.github.com/yaml/libyaml/tar.gz/refs/tags/0.2.5 \
    fa240dbf262be053f3898006d502d514936c818e422afdcf33921c63bed9bf2e yaml License
compile yaml
extract https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz \
    eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3 zstd LICENSE
compile zstd/build/cmake -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_SHARED=OFF -DZSTD_BUILD_TESTS=OFF
extract https://www.leonerd.org.uk/code/libvterm/libvterm-0.3.3.tar.gz \
    09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0 vterm LICENSE
(cd vterm; patch -p1 <"$root/nix/libvterm-frontend.patch")
compile vterm -DSNAG_UNICODE_HEADER="$root/src/unicode.h"
extract https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.6/mbedtls-3.6.6.tar.bz2 \
    8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a tls LICENSE
(cd tls; perl scripts/config.pl set MBEDTLS_THREADING_C; perl scripts/config.pl set MBEDTLS_THREADING_PTHREAD)
compile tls -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DGEN_FILES=OFF -DMBEDTLS_FATAL_WARNINGS=OFF
extract https://curl.se/download/curl-8.20.0.tar.xz \
    63fe2dc148ba0ceae89922ef838f7e5c946272c2e78b7c59fab4b79d3ce2b896 curl COPYING
(cd curl; patch -p1 <"$root/nix/curl-mbedtls-write.patch")
compile curl -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DCURL_BUILD_EVERYTHING=OFF \
    -DCURL_USE_MBEDTLS=ON -DCURL_USE_OPENSSL=OFF -DCURL_DEFAULT_SSL_BACKEND=mbedtls \
    -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DUSE_NGHTTP2=OFF \
    -DUSE_LIBIDN2=OFF -DUSE_APPLE_IDN=OFF -DCURL_USE_GSSAPI=OFF -DCURL_BROTLI=OFF \
    -DCURL_ZSTD=ON -DCURL_ZLIB=ON -DCURL_CA_BUNDLE=none -DCURL_CA_PATH=none \
    -DCURL_DISABLE_{DICT,FILE,FTP,GOPHER,IMAP,IPFS,LDAP,LDAPS,MQTT,POP3,RTSP,SMTP,TELNET,TFTP}=ON
fetch https://curl.se/ca/cacert-2026-12-03.pem \
    e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12
cp "$cache/cacert-2026-12-03.pem" "$prefix/cacert.pem"
