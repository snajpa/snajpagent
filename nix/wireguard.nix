# SPDX-License-Identifier: GPL-2.0-only
{ pkgs }:
pkgs.fetchurl {
  name = "wireguard-lwip-cfba916.tar.gz";
  url = "https://codeload.github.com/smartalock/wireguard-lwip/tar.gz/cfba91666590e86bd67842c71cedf9a423be823a";
  sha256 = "cb44505fecf411390b09f2f8058244fa73442b6f57ec39c2cea3358e7c94c4ba";
}
