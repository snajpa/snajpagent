#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Adapt the pinned wireguard-lwip tree to the POSIX packet interface. Leave
# the protocol and its crypto sources intact. Upstream indexes peers in a
# byte and ships storage for one peer; our published profiles hold 1024.
set -eu
archive=$1
dest=$2
mkdir -p "$dest"
tar -xf "$archive" -C "$dest" --strip-components=1
cd "$dest/src"
for f in wireguard-platform.h wireguard.c wireguard.h wireguardif.c wireguardif.h; do
    sed -e 's@^#include "lwip/.*@#include "wg_port.h"@' \
        -e 's/^#define WIREGUARD_MAX_PEERS 1$/#define WIREGUARD_MAX_PEERS 1024/' \
        -e 's/^#define WIREGUARD_MAX_SRC_IPS 2$/#define WIREGUARD_MAX_SRC_IPS 16/' \
        -e 's/uint8_t wireguard_peer_index/uint16_t wireguard_peer_index/g' \
        -e 's/uint8_t peer_index/uint16_t peer_index/g' \
        -e 's/u8_t \(\**peer_index\)/uint16_t \1/g' \
        -e 's/uint8_t result = 0xFF;/uint16_t result = UINT16_MAX;/' \
        -e '/^uint16_t wireguard_peer_index(/,/^}/s/uint8_t x;/uint16_t x;/' \
        -e 's/^#define WIREGUARDIF_INVALID_INDEX .*/#define WIREGUARDIF_INVALID_INDEX UINT16_MAX/' \
        "$f" >"$f.tmp"
    mv "$f.tmp" "$f"
done
grep -q '^#define WIREGUARD_MAX_PEERS 1024$' wireguard-platform.h
grep -q 'uint16_t wireguard_peer_index(' wireguard.c
