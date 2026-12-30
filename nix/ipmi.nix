# SPDX-License-Identifier: GPL-2.0-only
{ pkgs }:
pkgs.fetchurl {
  name = "ipmitool-d62a996.tar.gz";
  url = "https://codeberg.org/IPMITool/ipmitool/archive/d62a996c8bad7b3f8d67ffe3742985a3c96ed218.tar.gz";
  sha256 = "b2e0600cc91c75781764378123150905cb61f6f0ceffee807c0f72f4255feb35";
}
