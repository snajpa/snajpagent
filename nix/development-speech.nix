# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, source }:
let
  lib = pkgs.lib;
  pins = builtins.fromJSON (builtins.readFile (source + "/native/speech/sources.json"));
  archives = lib.mapAttrs (_: spec: pkgs.fetchurl { inherit (spec) url sha256; }) pins;
  vendor = pkgs.rustPlatform.importCargoLock {
    lockFileContents = builtins.readFile (source + "/native/speech/Cargo.lock");
  };
in pkgs.stdenv.mkDerivation {
  pname = "snajpagent-development-speech";
  version = "0.0.0";
  src = lib.sourceByRegex source [
    "COPYING" "native" "native/(speech|speech-tokenizer|tensor-file)(/.*)?"
    "tools" "tools/native_voice_(sources|notices)\\.py"
  ];
  nativeBuildInputs = [ pkgs.cargo pkgs.rustc pkgs.python3 ];
  dontConfigure = true;
  dontStrip = true;
  postPatch = ''
    python3 tools/native_voice_sources.py \
      --ptts-archive ${archives.ptts} --xn-archive ${archives.xn}
    mkdir .cargo
    cat > .cargo/config.toml <<EOF
    [source.crates-io]
    replace-with = "vendored-sources"
    [source.vendored-sources]
    directory = "${vendor}"
    EOF
  '';
  buildPhase = ''
    runHook preBuild
    export CARGO_HOME="$TMPDIR/cargo-home" CARGO_NET_OFFLINE=true
    export CARGO_BUILD_JOBS="$NIX_BUILD_CORES"
    cargo build --manifest-path native/speech/Cargo.toml --release --locked --offline \
      ${lib.optionalString pkgs.stdenv.hostPlatform.isDarwin "--features accelerate"}
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    mkdir -p "$out/lib" "$out/share/snajpagent-speech"
    cp native/speech/target/release/libsnajpagent_speech.a "$out/lib/"
    cp native/speech/NOTICE.md native/speech/LICENSE.upstream "$out/share/snajpagent-speech/"
    runHook postInstall
  '';
}
