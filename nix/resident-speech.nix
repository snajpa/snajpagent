# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, source, target }:
let
  lib = pkgs.lib;
  root = /. + toString source;
  speechSource = lib.fileset.toSource {
    inherit root;
    fileset = lib.fileset.unions (map (path: root + "/${path}") [
      "COPYING" "native/speech" "native/speech-tokenizer" "native/tensor-file"
      "tools/native_voice_sources.py" "tools/native_voice_notices.py"
    ]);
  };
  toolchain = import ./rust-binary.nix { inherit pkgs; };
  pins = builtins.fromJSON (builtins.readFile (source + "/native/speech/sources.json"));
  archives = lib.mapAttrs (_: spec: pkgs.fetchurl {
    inherit (spec) url sha256;
  }) pins;
  vendor = pkgs.rustPlatform.importCargoLock {
    lockFileContents = builtins.readFile (source + "/native/speech/Cargo.lock");
  };
  features = lib.optionalString (lib.hasSuffix "apple-darwin" target) "--features accelerate";
in assert builtins.elem target [
  "x86_64-unknown-linux-musl" "x86_64-apple-darwin" "aarch64-apple-darwin"
]; pkgs.stdenv.mkDerivation {
  pname = "snajpagent-speech-${target}";
  version = "0.0.0";
  src = speechSource;
  nativeBuildInputs = [ toolchain pkgs.python3 ];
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
    export CARGO_HOME="$TMPDIR/cargo-home"
    export CARGO_NET_OFFLINE=true
    export CARGO_BUILD_JOBS="$NIX_BUILD_CORES"
    export MACOSX_DEPLOYMENT_TARGET=11.0
    cargo build --manifest-path native/speech/Cargo.toml --release --locked --offline \
      --target ${target} ${features}
    cargo metadata --manifest-path native/speech/Cargo.toml --locked --offline \
      --format-version 1 --filter-platform ${target} ${features} > dependency-graph.json
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    mkdir -p "$out/lib" "$out/share/snajpagent-speech"
    cp native/speech/target/${target}/release/libsnajpagent_speech.a "$out/lib/"
    cp dependency-graph.json native/speech/NOTICE.md native/speech/LICENSE.upstream \
      "$out/share/snajpagent-speech/"
    python3 tools/native_voice_notices.py dependency-graph.json \
      "$out/share/snajpagent-speech/licenses"
    mkdir "$out/share/snajpagent-speech/rust"
    cp ${toolchain}/share/doc/rust/COPYRIGHT-library.html \
      "$out/share/snajpagent-speech/rust/"
    runHook postInstall
  '';
}
