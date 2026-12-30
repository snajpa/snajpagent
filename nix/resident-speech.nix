# SPDX-License-Identifier: GPL-2.0-only
# Link the Rust applet and, where available, speech into one LTO unit.
{ pkgs, source, target, speech ? true, fullLto ? true, native ? false }:
let
  lib = pkgs.lib;
  speechSource = lib.sourceByRegex source [
    "COPYING" "native" "native/(speech|speech-tokenizer|tensor-file)(/.*)?"
    "native/toolbox" "native/toolbox/(Cargo.*|lib.rs|ripgrep.patch|sources.json)"
    "tools" "tools/native_voice_(sources|notices)\\.py"
  ];
  toolchain = import ./rust-binary.nix { inherit pkgs target; };
  pins = builtins.fromJSON (builtins.readFile (source + "/native/speech/sources.json"));
  toolbox = builtins.fromJSON (builtins.readFile (source + "/native/toolbox/sources.json"));
  archives = lib.mapAttrs (_: spec: pkgs.fetchurl {
    inherit (spec) url sha256;
  }) pins;
  vendor = pkgs.rustPlatform.importCargoLock {
    lockFileContents = builtins.readFile (source + "/native/toolbox/Cargo.lock");
  };
  # Rust publishes no OpenBSD std. Build it from the matching distribution's
  # sources with exactly its shipped Cargo.lock and no network access.
  buildStd = target == "x86_64-unknown-openbsd";
  stdVendor = pkgs.rustPlatform.importCargoLock { lockFile = ./rust-std.lock; };
  packages = if !buildStd then vendor else pkgs.symlinkJoin {
    name = "snajpagent-rust-sources";
    paths = [ vendor stdVendor ];
  };
  features = lib.optionalString speech (if lib.hasSuffix "apple-darwin" target
    then "--features accelerate" else "--features speech");
in pkgs.stdenv.mkDerivation {
  pname = "snajpagent-toolbox-${target}";
  version = "0.0.0";
  src = speechSource;
  nativeBuildInputs = [ pkgs.python3 ] ++ (if native then [ pkgs.rustc pkgs.cargo ] else [ toolchain ]);
  dontConfigure = true;
  dontStrip = true;
  postPatch = ''
    python3 tools/native_voice_sources.py \
      --ptts-archive ${archives.ptts} --xn-archive ${archives.xn}
    mkdir -p build/ripgrep
    tar -xzf ${pkgs.fetchurl toolbox.ripgrep} --strip-components=1 -C build/ripgrep
    patch -d build/ripgrep -p1 < native/toolbox/ripgrep.patch
    mkdir .cargo
    cat > .cargo/config.toml <<EOF
    [source.crates-io]
    replace-with = "vendored-sources"
    [source.vendored-sources]
    directory = "${packages}"
    EOF
  '';
  buildPhase = ''
    runHook preBuild
    export CARGO_HOME="$TMPDIR/cargo-home"
    export CARGO_NET_OFFLINE=true
    ${lib.optionalString (!fullLto) "export CARGO_PROFILE_RELEASE_LTO=thin"}
    ${lib.optionalString (!speech) "export CARGO_PROFILE_RELEASE_PANIC=abort"}
    ${lib.optionalString buildStd ''
      cmp ${./rust-std.lock} ${toolchain}/lib/rustlib/src/rust/library/Cargo.lock
      export RUSTC_BOOTSTRAP=1
    ''}
    export CARGO_BUILD_JOBS="$NIX_BUILD_CORES"
    export MACOSX_DEPLOYMENT_TARGET=11.0
    cargo build --manifest-path native/toolbox/Cargo.toml --release --locked --offline \
      --target ${target} ${features} ${lib.optionalString buildStd "-Zbuild-std=std,panic_abort"}
    cargo metadata --manifest-path native/toolbox/Cargo.toml --locked --offline \
      --format-version 1 --filter-platform ${target} ${features} > dependency-graph.json
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    mkdir -p "$out/lib" "$out/share/snajpagent-speech"
    cp native/toolbox/target/${target}/release/libsnajpagent_toolbox.a "$out/lib/"
    cp dependency-graph.json "$out/share/snajpagent-speech/"
    ${lib.optionalString speech ''
      cp native/speech/NOTICE.md native/speech/LICENSE.upstream "$out/share/snajpagent-speech/"
    ''}
    python3 tools/native_voice_notices.py dependency-graph.json \
      "$out/share/snajpagent-speech/licenses"
    ${lib.optionalString (!native) ''
      mkdir "$out/share/snajpagent-speech/rust"
      cp ${toolchain}/share/doc/rust/COPYRIGHT-library.html \
        "$out/share/snajpagent-speech/rust/"
    ''}
    runHook postInstall
  '';
}
