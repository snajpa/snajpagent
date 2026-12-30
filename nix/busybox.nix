# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, source, platform, stdenv ? pkgs.stdenv, arch ? "", cc ? null, cflags ? "", rg ? true }:
let
  lib = pkgs.lib;
  windows = platform == "Windows";
  pins = builtins.fromJSON (builtins.readFile (source + "/native/toolbox/sources.json"));
  archive = if windows then pins.busybox-w32 else pins.busybox;
  recipe = lib.sourceByRegex source [ "native" "native/toolbox" "native/toolbox/busybox.*" ];
in stdenv.mkDerivation {
  name = "snajpagent-busybox-${platform}";
  src = pkgs.fetchurl archive;
  nativeBuildInputs = [ pkgs.python3 pkgs.bzip2 pkgs.buildPackages.stdenv.cc ];
  dontConfigure = true;
  dontStrip = true;
  buildPhase = ''
    runHook preBuild
    export HOST_CC=${pkgs.stdenv.cc}/bin/cc
    ${lib.optionalString (cc != null) ''
      export CC="${cc}"
      export AR=${pkgs.llvmPackages_21.llvm}/bin/llvm-ar
    ''}
    export ARCH="${arch}" BOX_CFLAGS="${cflags}"
    python3 ${recipe}/native/toolbox/busybox.py ${platform} ${lib.optionalString rg "--rg"}
    ${lib.optionalString windows ''
      # The Windows port defines POSIX APIs (including regex, clock and file
      # access). Make all definitions private to the port, including calls
      # between objects, so they cannot interpose on the agent or Rust.
      tools=${pkgs.llvmPackages_21.llvm}/bin
      "$tools/llvm-nm" --format=posix --defined-only --extern-only libbusybox.a |
        awk '$2 ~ /^[TDBRC]$/ && $1 ~ /^[a-zA-Z]/ && $1 !~ /^snag_/ {print $1, "snag_bb_"$1}' |
        sort -u > symbols
      grep -q '^clock_gettime ' symbols
      "$tools/llvm-objcopy" --redefine-syms=symbols libbusybox.a
    ''}
    runHook postBuild
  '';
  installPhase = ''
    mkdir -p "$out/lib" "$out/share/snajpagent/busybox"
    cp libbusybox.a "$out/lib/"
    cp LICENSE AUTHORS .config include/NUM_APPLETS.h "$out/share/snajpagent/busybox/"
  '';
}
