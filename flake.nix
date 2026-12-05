# SPDX-License-Identifier: GPL-2.0-only
{
  description = "snajpagent native development environment";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" ];
      forSystems = nixpkgs.lib.genAttrs systems;
      development = system: import ./nix/development.nix {
        pkgs = import nixpkgs { inherit system; };
        source = self;
      };
    in {
      devShells = forSystems (system: { default = (development system).shell; });
      checks = forSystems (system: { development = (development system).check; });
    };
}
