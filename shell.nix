# SPDX-License-Identifier: GPL-2.0-only
{ system ? builtins.currentSystem }:
let
  lock = builtins.fromJSON (builtins.readFile ./flake.lock);
  pin = lock.nodes.nixpkgs.locked;
  nixpkgs = builtins.fetchTarball {
    url = "https://github.com/${pin.owner}/${pin.repo}/archive/${pin.rev}.tar.gz";
    sha256 = pin.narHash;
  };
in (import ./nix/development.nix {
  pkgs = import nixpkgs { inherit system; };
  source = ./.;
}).shell
