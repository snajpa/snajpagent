# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, source }:
import ./resident-speech.nix {
  inherit pkgs source;
  target = pkgs.stdenv.hostPlatform.rust.rustcTarget;
  native = true;
  fullLto = false;
}
