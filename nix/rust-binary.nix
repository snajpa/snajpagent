# SPDX-License-Identifier: GPL-2.0-only
{ pkgs }:
let
  pins = builtins.fromJSON (builtins.readFile ./rust-binary-sources.json);
  archives = pkgs.lib.mapAttrs (_: spec: pkgs.fetchurl spec) pins.components;
in assert pkgs.stdenv.buildPlatform.system == "x86_64-linux";
pkgs.stdenv.mkDerivation {
  pname = "snajpagent-rust-binary";
  version = pins.version;
  dontUnpack = true;
  dontConfigure = true;
  dontBuild = true;
  dontStrip = true;
  nativeBuildInputs = [ pkgs.autoPatchelfHook ];
  buildInputs = [ pkgs.stdenv.cc.cc.lib pkgs.zlib ];
  installPhase = ''
    runHook preInstall
    for archive in ${toString (builtins.attrValues archives)}; do
      mkdir component
      tar -xJf "$archive" -C component --strip-components=1
      bash component/install.sh --prefix="$out" --disable-ldconfig
      rm -r component
    done
    runHook postInstall
  '';
}
