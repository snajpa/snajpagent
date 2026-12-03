# SPDX-License-Identifier: GPL-2.0-only
{ pkgs }:
{
  pname = "whisper-cpp";
  version = "79b11911";
  patches = [
    ./whisper-abort-scheduler.patch
    ./whisper-vad-context.patch
    ./whisper-no-speech.patch
  ];
  src = pkgs.fetchurl {
    url = "https://codeload.github.com/ggml-org/whisper.cpp/tar.gz/79b11911d9d38c4be2fc7dc8b4efeff3324c090f";
    name = "whisper-79b11911.tar.gz";
    sha256 = "083d9a199b1c430580b588c328005a76afc99286111d07d14c2152096d159b20";
  };
}
