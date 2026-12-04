# SPDX-License-Identifier: GPL-2.0-only
{ pkgs }:
pkgs.applyPatches {
  name = "miniaudio-duplex-source";
  src = pkgs.miniaudio.src;
  patches = [
    ./miniaudio-duplex-underrun.patch
    ./miniaudio-capture-error.patch
    ./miniaudio-duplex-resampling.patch
    ./miniaudio-playback-cache.patch
    ./miniaudio-capture-clock.patch
    ./miniaudio-capture-boundary.patch
    ./miniaudio-alsa-capture-error.patch
  ];
}
