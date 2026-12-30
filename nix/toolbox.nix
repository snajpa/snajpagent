# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, source, debug, rustTarget ? null, speech ? false, extraLibs ? "", ... }@args:
let
  lib = pkgs.lib;
  rg = rustTarget != null;
  busybox = import ./busybox.nix ((builtins.removeAttrs args [
    "debug" "rustTarget" "speech" "extraLibs"
  ]) // { inherit rg; });
  rust = import ./resident-speech.nix {
    inherit pkgs source speech;
    target = rustTarget;
    fullLto = !debug;
  };
  rustLib = "${rust}/lib/libsnajpagent_toolbox.a";
in assert speech -> rg; {
  inherit rustLib;
  libs = "${busybox}/lib/libbusybox.a" + lib.optionalString (rg && !speech) " ${rustLib}"
    + " ${extraLibs}";
  install = ''
    mkdir -p "$out/share/snajpagent"
    cp -R ${busybox}/share/snajpagent/busybox "$out/share/snajpagent/"
    ${lib.optionalString rg ''
      cp -R ${rust}/share/snajpagent-speech "$out/share/snajpagent/${if speech then "snajpagent-speech" else "ripgrep"}"
    ''}
  '';
}
