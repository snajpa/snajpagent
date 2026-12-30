# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, target }:
let
  pins = builtins.fromJSON (builtins.readFile ./rust-binary-sources.json);
  archives = map (component: pkgs.fetchurl pins.components.${component}) [
    "rustc-x86_64-unknown-linux-gnu" "cargo-x86_64-unknown-linux-gnu"
    "rust-std-x86_64-unknown-linux-gnu"
    (if target == "x86_64-unknown-openbsd" then "rust-src" else "rust-std-${target}")
  ];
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
    for archive in ${toString archives}; do
      mkdir component
      tar -xJf "$archive" -C component --strip-components=1
      bash component/install.sh --prefix="$out" --disable-ldconfig
      rm -r component
    done
    # Only the host toolchain is executable. Avoid patching foreign ELF
    # shared std libraries: Cargo uses their static rlibs exclusively.
    ${pkgs.lib.optionalString (pkgs.lib.hasInfix "bsd" target || pkgs.lib.hasSuffix "android" target) ''
      rm -f "$out/lib/rustlib/${target}/lib/"*.so
    ''}
    runHook postInstall
  '';
}
