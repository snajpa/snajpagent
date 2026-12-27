# SPDX-License-Identifier: GPL-2.0-only
# HTTP(S) for providers, MCP and updates; WS(S) for realtime voice.
# curl's HTTP_ONLY switch also disables WebSockets.
lib: let
  unused = [
    "dict" "file" "ftp" "gopher" "imap" "ipfs" "ldap" "ldaps"
    "mqtt" "pop3" "rtsp" "smtp" "telnet" "tftp"
  ];
in {
  configure = map (name: "--disable-${name}") unused;
  cmake = map (name: "-DCURL_DISABLE_${lib.toUpper name}=ON") unused;
}
