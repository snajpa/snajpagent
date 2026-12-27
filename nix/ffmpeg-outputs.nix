# SPDX-License-Identifier: GPL-2.0-only
# Probe before the adapter's format allowlist, so keep all demuxers, parsers
# and decoders. Only PNG packets and FLAC in a FLAC container are written.
[
  "--disable-encoders" "--enable-encoder=flac,png"
  "--disable-muxers" "--enable-muxer=flac"
  # FFmpeg selects decoder/demuxer dependencies. Also retain filters looked
  # up by name in demux.c and concatdec.c, and the direct packet passthrough.
  "--disable-bsfs"
  "--enable-bsf=extract_extradata,h264_mp4toannexb,null"
  # src/av.c sets custom AVIO in both directions and rejects nested opens.
  "--disable-protocols"
]
