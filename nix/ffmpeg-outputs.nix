# SPDX-License-Identifier: GPL-2.0-only
# src/av.c discovers arbitrary inputs. Its only outputs are PNG packets and
# FLAC in a FLAC container. Other registrations keep entire encoders alive.
[
  "--disable-encoders" "--enable-encoder=flac,png"
  "--disable-muxers" "--enable-muxer=flac"
]
