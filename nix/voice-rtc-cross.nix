# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, sourcePkgs, cmakeLibrary, autotoolsLibrary, tls, cxxFlags ? null, cxxLibraries ? null,
  rtcFlags ? [], opusFlags ? [], opusCflags ? "",
  rtcPatches ? [], srtpPatches ? [], srtpFlags ? [], sctpPatches ? [] }:
let
  source = import ./voice-rtc.nix { inherit pkgs; target = sourcePkgs; };
  vad = cmakeLibrary source.vad [ "-DENABLE_EXAMPLES=OFF" ] [];
  speex = (autotoolsLibrary sourcePkgs.speexdsp [
    "--disable-examples" "--disable-sse" "--disable-neon"
  ] []).overrideAttrs (old: {
    patches = (old.patches or []) ++ [ ./speexdsp-cold-residual.patch ];
    # The Windows source patch changes Makefile.am; regenerate its outputs.
    nativeBuildInputs = (old.nativeBuildInputs or []) ++ [ pkgs.autoreconfHook ];
    postConfigure = (old.postConfigure or "") + ''
      # OpenBSD libtool assumes native ranlib's timestamp-only option.
      # LLVM rebuilds the archive index; other targets have no -t to remove.
      substituteInPlace libtool --replace-quiet 'RANLIB -t' 'RANLIB'
    '';
  });
  juice = cmakeLibrary source.juice [ "-DNO_TESTS=ON" "-DNO_SERVER=ON" ] [];
  srtp = (cmakeLibrary sourcePkgs.srtp ([ "-DENABLE_OPENSSL=OFF" "-DLIBSRTP_TEST_APPS=OFF" ] ++ srtpFlags) []).overrideAttrs (old: {
    patches = (old.patches or []) ++ srtpPatches;
    postPatch = (old.postPatch or "") + ''
      # ntohl() is u_long under Windows (winsock); align the %08x debug formats.
      substituteInPlace srtp/srtp.c \
        --replace-fail 'ntohl(ssrc))' '(unsigned int)ntohl(ssrc))' \
        --replace-fail 'ntohl(hdr->ssrc))' '(unsigned int)ntohl(hdr->ssrc))'
    '';
  });
  sctp = cmakeLibrary (sourcePkgs.usrsctp // {
    patches = (sourcePkgs.usrsctp.patches or []) ++ sctpPatches;
  }) [
    "-Dsctp_build_programs=OFF" "-Dsctp_build_shared_lib=OFF" "-Dsctp_werror=OFF"
  ] [];
  plog = cmakeLibrary sourcePkgs.plog [ "-DPLOG_BUILD_SAMPLES=OFF" "-DPLOG_BUILD_TESTS=OFF" ] [];
  opus = (cmakeLibrary sourcePkgs.libopus ([ "-DOPUS_BUILD_PROGRAMS=OFF" "-DOPUS_BUILD_TESTING=OFF" ] ++ opusFlags) []).overrideAttrs (old:
    pkgs.lib.optionalAttrs (opusCflags != "") {
      NIX_CFLAGS_COMPILE = "${old.NIX_CFLAGS_COMPILE or ""} ${opusCflags}";
    });
  rtc = (cmakeLibrary sourcePkgs.libdatachannel [
    "-DUSE_NICE=OFF" "-DUSE_MBEDTLS=ON" "-DPREFER_SYSTEM_LIB=ON" "-DUSE_SYSTEM_JUICE=ON"
    "-DNO_WEBSOCKET=ON" "-DNO_EXAMPLES=ON" "-DNO_TESTS=ON"
  ] [ juice srtp sctp plog tls ]).overrideAttrs (old: {
    patches = (old.patches or []) ++ rtcPatches;
    preConfigure = old.preConfigure
      + pkgs.lib.optionalString (rtcFlags != [])
          ("cmakeFlagsArray+=(" + pkgs.lib.concatStringsSep " " (map pkgs.lib.escapeShellArg rtcFlags) + ")\n")
      + pkgs.lib.optionalString (cxxFlags != null) ''
        cmakeFlagsArray+=("-DCMAKE_CXX_FLAGS=${cxxFlags}" "-DCMAKE_EXE_LINKER_FLAGS=${cxxLibraries}")
      '';
  });
in {
  inherit rtc juice srtp sctp opus speex vad;
  dependencies = [ rtc juice srtp sctp opus speex vad ];
  aecCflags = "-I${speex}/include -I${vad}/include";
  aecLibs = "-L${speex}/lib -lspeexdsp -L${vad}/lib -lfvad";
  cflags = "-DRTC_STATIC -I${rtc}/include -I${opus}/include";
  libs = "-L${rtc}/lib -ldatachannel -L${juice}/lib -ljuice -L${srtp}/lib -lsrtp2 -L${sctp}/lib -lusrsctp -L${opus}/lib -lopus -L${tls}/lib -lmbedtls -lmbedx509 -lmbedcrypto";
}
