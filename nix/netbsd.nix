# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, sourcePkgs, osVersion ? "5.2.3" }:
let
  inherit (pkgs) lib;
  legacy = lib.versionOlder osVersion "6.0";
  early = lib.versionOlder osVersion "4.0";
  target = "x86_64-unknown-netbsd${if early then "2.0" else if legacy then "5.2" else osVersion}";
  setSuffix = if legacy then "tgz" else "tar.xz";
  # The pinned releases have moved off the current distribution mirrors.
  mirrors = [ "https://archive.netbsd.org/pub/NetBSD-archive" ] ++ lib.optionals (!legacy) [
    "https://cdn.netbsd.org/pub/NetBSD"
    "https://ftp.netbsd.org/pub/NetBSD"
    "https://ftp.funet.fi/pub/NetBSD"
    "https://ftp.nluug.nl/pub/NetBSD"
    "https://mirrorservice.org/sites/ftp.netbsd.org/pub/NetBSD"
    "https://ftp.jaist.ac.jp/pub/NetBSD"
  ];
  urls = set: map (mirror:
    "${mirror}/NetBSD-${osVersion}/amd64/binary/sets/${set}.${setSuffix}") mirrors;
  llvm = pkgs.llvmPackages_21;
  tools = "${llvm.llvm}/bin";
  legacyRt = pkgs.runCommand "legacyrt-netbsd-${osVersion}" {} ''
    mkdir -p $out/lib
    ${compiler} --target=${target} --sysroot=${sdk} -Os -fno-stack-protector \
      -c ${./legacy-rt-shim.c} -o legacyrt.o
    ${tools}/llvm-ar rcs $out/lib/liblegacyrt.a legacyrt.o
  '';
  sdk = pkgs.stdenvNoCC.mkDerivation {
    pname = "netbsd-amd64-sysroot";
    version = osVersion;
    src = pkgs.fetchurl {
      urls = urls "base";
      sha256 = if early then "38ee62cbf6a62e2e7246aae60890651e99ad042cbfd85d47531d26bbea9e2629"
        else if legacy then "693a8018ec6271cfc8a267ee8364de6a125d1483f47e9bc6bcaec507c2c0f784"
        else "ec59d1198dad7de81771bfb93f50425241bc51331b4c50ba7a163ca4d6acd427";
    };
    compilerSet = pkgs.fetchurl {
      urls = urls "comp";
      sha256 = if early then "3021879518b90a9dfe701fb4a2c9e16b3ed76b715cb49631fc59d4b33fe541cb"
        else if legacy then "90be70dec28c68db354564d810613f48a7ed2d17d9cff2b381e3f9db4f94f54e"
        else "02e51e63e05b54f9d30d4d566c55e96e1b8b36fb8e870b1cc3ed9494d93d11f3";
    };
    nativeBuildInputs = [ pkgs.libarchive pkgs.python3 ];
    dontUnpack = true;
    dontConfigure = true;
    dontBuild = true;
    dontFixup = true;
    installPhase = ''
      mkdir -p "$out"
      bsdtar -xf "$src" -C "$out"
      bsdtar -xf "$compilerSet" -C "$out"
      python3 - "$out" <<'PYSDK'
      import os, sys
      root = sys.argv[1]
      for directory, dirs, files in os.walk(root):
          for name in dirs + files:
              path = os.path.join(directory, name)
              if os.path.islink(path):
                  dest = os.readlink(path)
                  if dest.startswith("/"):
                      os.unlink(path)
                      os.symlink(os.path.relpath(root + dest, directory), path)
      PYSDK
    '';
  };
  compilerBuiltins = pkgs.runCommand "compiler-rt-netbsd-${osVersion}" {} ''
    mkdir -p "$out/lib"
    # GCC 3's 128-bit division symbols use a pre-Clang calling convention.
    for file in emutls.c ${lib.optionalString early "udivti3.c umodti3.c udivmodti4.c"}; do
      ${llvm.clang-unwrapped}/bin/clang --target=${target} --sysroot=${sdk} \
        -Os -g -fPIC -D_NETBSD_SOURCE \
        -c ${llvm.compiler-rt.src}/compiler-rt/lib/builtins/"$file" -o "$file.o"
    done
    ${tools}/llvm-ar rcs "$out/lib/libclang_rt.builtins.a" ./*.o
  '';
  compilerWrapper = pkgs.runCommand "netbsd-${osVersion}-clang" {} ''
    mkdir -p "$out/bin"
    cat > "$out/bin/clang" <<'SH'
    #!${pkgs.runtimeShell}
    link=1
    shared=0
    for arg in "$@"; do
      case "$arg" in
        -c|-S|-E|-M|-MM|-fsyntax-only|--version|-dump*|-print*) link=0;;
        -shared) shared=1;;
      esac
    done
    cc=${llvm.clang-unwrapped}/bin/clang
    extra=()
    # Native signal.h uses GNU89 extern-inline semantics, not C99 semantics.
    inlineFlags=(-fgnu89-inline)
    case "$0" in *++) cc="$cc++"; inlineFlags=(); extra=(-lstdc++ -lm -lgcc_s);; esac
    if [ "$link" = 0 ]; then exec "$cc" "''${inlineFlags[@]}" "$@"; fi
    start=(${sdk}/usr/lib/crt0.o ${sdk}/usr/lib/crti.o ${sdk}/usr/lib/${if legacy then "crtbegin.o" else "crtbeginS.o"})
    end=(${sdk}/usr/lib/${if legacy then "crtend.o" else "crtendS.o"} ${sdk}/usr/lib/crtn.o)
    # The NetBSD 5 ELF loader accepts only two PT_LOAD segments.
    flags=(-Wl,${if legacy then "-no-pie,--no-rosegment,-z,norelro," else "-pie,-z,relro,-z,now,"}-e,_start,--dynamic-linker=/libexec/ld.elf_so)
    if [ "$shared" = 1 ]; then
      start=(${sdk}/usr/lib/crti.o ${sdk}/usr/lib/crtbeginS.o)
      end=(${sdk}/usr/lib/crtendS.o ${sdk}/usr/lib/crtn.o)
      flags=()
    fi
    exec "$cc" "''${inlineFlags[@]}" -nostdlib "''${flags[@]}" "''${start[@]}" "$@" \
      -L${sdk}/usr/lib -L${sdk}/lib -Wl,-Bdynamic "''${extra[@]}" -lpthread -lc ${lib.optionalString legacy "${compilerBuiltins}/lib/libclang_rt.builtins.a"} ${sdk}/usr/lib/libgcc.a "''${end[@]}"
    SH
    chmod +x "$out/bin/clang"
    ln -s clang "$out/bin/clang++"
  '';
  compiler = "${compilerWrapper}/bin/clang";
  cxxCompiler = "${compilerWrapper}/bin/clang++";
  # NetBSD 5 lacks the ELF TLS runtime; retain TLS through compiler-rt.
  cflags = "-Os -g -ffunction-sections -fdata-sections -D_NETBSD_SOURCE -fPIC ${if early then "-fno-stack-protector" else "-fstack-protector-strong"} ${lib.optionalString legacy "-femulated-tls"}";
  ldflags = "--ld-path=${llvm.lld}/bin/ld.lld ${lib.optionalString legacy "-femulated-tls"}";
  cmakeLibrary = package: flags: dependencies:
    pkgs.stdenvNoCC.mkDerivation {
      pname = "${package.pname}-netbsd-amd64";
      inherit (package) version src;
      patches = package.patches or [];
      nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.pkg-config pkgs.perl pkgs.python3 ];
      buildInputs = dependencies;
      strictDeps = true;
      enableParallelBuilding = true;
      dontStrip = true;
      cmakeBuildType = "MinSizeRel";
      preConfigure = ''
        export PKG_CONFIG_PATH=
        export PKG_CONFIG_LIBDIR=${lib.escapeShellArg
          (lib.concatMapStringsSep ":" (dep: "${dep}/lib/pkgconfig") dependencies)}
        cmakeFlagsArray+=(
          "-DCMAKE_C_FLAGS=${cflags}"
          "-DCMAKE_CXX_FLAGS=${cflags} -stdlib=libstdc++"
          "-DCMAKE_EXE_LINKER_FLAGS=${ldflags}"
        )
      '';
      cmakeFlags = [
        "-DCMAKE_SYSTEM_NAME=NetBSD" "-DCMAKE_SYSTEM_VERSION=${osVersion}"
        "-DCMAKE_SYSTEM_PROCESSOR=amd64" "-DCMAKE_SYSROOT=${sdk}"
        "-DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER"
        "-DCMAKE_C_COMPILER=${compiler}" "-DCMAKE_C_COMPILER_TARGET=${target}"
        "-DCMAKE_CXX_COMPILER=${cxxCompiler}"
        "-DCMAKE_CXX_COMPILER_TARGET=${target}"
        "-DCMAKE_AR=${tools}/llvm-ar" "-DCMAKE_RANLIB=${tools}/llvm-ranlib"
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.10"
        "-DCMAKE_PREFIX_PATH=${lib.concatStringsSep ";" dependencies}"
        "-DCMAKE_INSTALL_LIBDIR=lib" "-DCMAKE_INSTALL_INCLUDEDIR=include"
        "-DCMAKE_INSTALL_BINDIR=bin" "-DBUILD_SHARED_LIBS=OFF" "-DBUILD_TESTING=OFF"
      ] ++ flags;
    };
  autotoolsLibrary = package: flags: dependencies:
    pkgs.stdenvNoCC.mkDerivation {
      pname = "${package.pname}-netbsd-amd64";
      inherit (package) version src;
      nativeBuildInputs = [ pkgs.pkg-config pkgs.perl pkgs.texinfo llvm.llvm ];
      buildInputs = dependencies;
      strictDeps = true;
      enableParallelBuilding = true;
      dontStrip = true;
      configurePlatforms = [];
      configureFlags = [
        "--build=${pkgs.stdenv.buildPlatform.config}" "--host=${target}"
        "--disable-shared" "--enable-static" "--with-pic" "--disable-dependency-tracking"
      ] ++ flags;
      preConfigure = ''
        export CC="${compiler} --target=${target} --sysroot=${sdk}"
        export CXX="${cxxCompiler} --target=${target} --sysroot=${sdk}"
        export AR=${tools}/llvm-ar RANLIB=${tools}/llvm-ranlib NM=${tools}/llvm-nm
        export STRIP=${tools}/llvm-strip LD=${llvm.lld}/bin/ld.lld
        export CFLAGS='${cflags}' CXXFLAGS='${cflags}' LDFLAGS='${ldflags}'
        export PKG_CONFIG_PATH=
        export PKG_CONFIG_LIBDIR=${lib.escapeShellArg
          (lib.concatMapStringsSep ":" (dep: "${dep}/lib/pkgconfig") dependencies)}
      '';
    };
  cxx = import ./bsd-cxx.nix {
    inherit pkgs autotoolsLibrary cflags llvm osVersion;
    os = "netbsd";
  };
  voiceRtc = import ./voice-rtc-cross.nix {
    inherit pkgs cmakeLibrary autotoolsLibrary tls; sourcePkgs = sourcePkgs;
    # NetBSD 2.0's sys/queue.h lacks TAILQ_FOREACH_SAFE.
    sctpPatches = [ ./usrsctp-bsd-tailq-safe.patch ./usrsctp-netbsd-route-in6.patch ./usrsctp-legacy-arc4random.patch ] ++ lib.optional legacy ./usrsctp-legacy-compat.patch;
    # NetBSD 2.0 lacks AI_ADDRCONFIG/AI_NUMERICSERV for getaddrinfo.
    rtcPatches = [ ./libdatachannel-legacy-ai-flags.patch ];
    cxxFlags = "${cflags} -stdlib=libstdc++ -pthread -fno-builtin-pow -fno-builtin-powf -nostdinc++ -isystem ${cxx}/include/c++ -isystem ${cxx}/include/c++/${target}${lib.optionalString early " -include ${./bsd-legacy-cxx.h}"}";
    cxxLibraries = "${ldflags} -L${cxx}/lib";
  };
  libyaml = cmakeLibrary sourcePkgs.libyaml [
    "-DBUILD_SHARED_LIBS=OFF" "-DBUILD_TESTING=OFF"
  ] [];
  jansson = cmakeLibrary sourcePkgs.jansson [
    "-DJANSSON_BUILD_SHARED_LIBS=OFF" "-DJANSSON_BUILD_DOCS=OFF"
    "-DJANSSON_WITHOUT_TESTS=ON" "-DJANSSON_EXAMPLES=OFF"
  ] [];
  ssh = import ./ssh.nix { inherit pkgs cmakeLibrary tls; bsd = true; oldNet = early; };
  tls = (cmakeLibrary sourcePkgs.mbedtls [
    "-DUSE_SHARED_MBEDTLS_LIBRARY=OFF" "-DENABLE_PROGRAMS=OFF"
    "-DENABLE_TESTING=OFF" "-DGEN_FILES=OFF"
  ] []).overrideAttrs (_: {
    postPatch = ''
      perl scripts/config.pl set MBEDTLS_THREADING_C
      perl scripts/config.pl set MBEDTLS_THREADING_PTHREAD
      # libdatachannel uses the DTLS-SRTP API; enable it (PROTO_DTLS is on).
      perl scripts/config.pl set MBEDTLS_SSL_DTLS_SRTP
      # NetBSD 5 exposes native monotonic clocks but advertises POSIX 1990.
      substituteInPlace library/platform_util.c \
        --replace-fail '|| defined(__HAIKU__)' '|| defined(__HAIKU__) || defined(__NetBSD__)'
      substituteInPlace library/net_sockets.c \
        --replace-fail 'fd >= FD_SETSIZE' '(unsigned int) fd >= FD_SETSIZE'
      # The RSA self-test uses the word-sized API provided by this native libc.
      substituteInPlace library/rsa.c \
        --replace-fail '#include <string.h>' '#include <string.h>
      #include <stdlib.h>' \
        --replace-fail 'arc4random_buf(output, len);' \
          'for (size_t i = 0; i < len; ++i) output[i] = (unsigned char) arc4random();'
    '';
  });
  zlib = cmakeLibrary sourcePkgs.zlib [
    "-DZLIB_BUILD_SHARED=OFF" "-DZLIB_BUILD_STATIC=ON" "-DZLIB_BUILD_TESTING=OFF"
  ] [];
  miniaudio = pkgs.runCommand "miniaudio-netbsd-threads" { nativeBuildInputs = [ pkgs.patch ]; } ''
    mkdir -p "$out"
    cp ${import ./miniaudio-source.nix { inherit pkgs; }}/miniaudio.h "$out/"
    chmod u+w "$out/miniaudio.h"
    patch -d "$out" -p1 < ${./miniaudio-openbsd35-headers.patch}
  '';
  av = pkgs.stdenvNoCC.mkDerivation {
    pname = "ffmpeg-headless-netbsd-${osVersion}";
    inherit (sourcePkgs.ffmpeg_8) version src;
    patches = sourcePkgs.ffmpeg_8.patches
      ++ lib.optionals early [ ./ffmpeg-legacy-libm.patch ./ffmpeg-openbsd35-hls.patch ];
    nativeBuildInputs = [ pkgs.pkg-config pkgs.perl pkgs.nasm llvm.llvm ];
    buildInputs = [ zlib ];
    strictDeps = true;
    enableParallelBuilding = true;
    dontStrip = true;
    configurePlatforms = [];
    configureFlags = (import ./ffmpeg-outputs.nix) ++ [
      "--enable-cross-compile" "--target-os=netbsd" "--arch=x86_64"
      "--enable-static" "--disable-shared" "--enable-pic"
      "--disable-autodetect" "--disable-network" "--disable-programs" "--disable-doc"
      "--disable-avdevice" "--disable-avfilter"
      "--enable-avcodec" "--enable-avformat" "--enable-avutil"
      "--enable-swresample" "--enable-swscale" "--enable-zlib"
      "--enable-pthreads" "--enable-safe-bitstream-reader" "--enable-pixelutils"
      "--disable-gpl" "--disable-version3" "--pkg-config-flags=--static"
    ];
    preConfigure = ''
      export PKG_CONFIG_PATH=
      export PKG_CONFIG_LIBDIR=${zlib}/lib/pkgconfig
      configureFlagsArray+=(
        "--host-cc=${pkgs.stdenv.cc}/bin/cc"
        "--cc=${compiler} --target=${target} --sysroot=${sdk}"
        "--cxx=${cxxCompiler} --target=${target} --sysroot=${sdk}"
        "--ar=${tools}/llvm-ar" "--ranlib=${tools}/llvm-ranlib"
        "--nm=${tools}/llvm-nm" "--strip=${tools}/llvm-strip"
        # Pre-C11 system assert.h lacks the macro; Clang supports the keyword.
        # Clang otherwise rewrites pow(2, x) to unavailable legacy libm symbols.
        "--extra-cflags=${cflags}${lib.optionalString legacy " -Dstatic_assert=_Static_assert"}${lib.optionalString early " -fno-builtin-pow -fno-builtin-powf"}"
        "--extra-ldflags=${ldflags}"
      )
    '';
  };
  png = (cmakeLibrary sourcePkgs.libpng [
    "-DPNG_SHARED=OFF" "-DPNG_STATIC=ON" "-DPNG_TESTS=OFF" "-DPNG_TOOLS=OFF"
  ] [ zlib ]).overrideAttrs (old: {
    # libpng's header generator invokes Clang directly, outside CMake's target rule.
    preConfigure = old.preConfigure + ''
      cmakeFlagsArray+=("-DCMAKE_C_FLAGS=${cflags} --target=${target} --sysroot=${sdk}")
    '';
  });
  freetype = cmakeLibrary sourcePkgs.freetype [
    "-DFT_DISABLE_BZIP2=ON" "-DFT_DISABLE_BROTLI=ON" "-DFT_DISABLE_HARFBUZZ=ON"
    "-DFT_REQUIRE_ZLIB=ON" "-DFT_REQUIRE_PNG=ON"
  ] [ zlib png ];
  expat = cmakeLibrary sourcePkgs.expat ([
    "-DEXPAT_SHARED_LIBS=OFF" "-DEXPAT_BUILD_TOOLS=OFF"
    "-DEXPAT_BUILD_EXAMPLES=OFF" "-DEXPAT_BUILD_TESTS=OFF" "-DEXPAT_BUILD_DOCS=OFF"
  ] ++ lib.optionals legacy [
    "-DEXPAT_DEV_URANDOM=OFF" "-DEXPAT_WITH_ARC4RANDOM=ON"
  ]) [];
  fontconfig = (autotoolsLibrary sourcePkgs.fontconfig [
    "--disable-docs" "--disable-docbook" "--disable-cache-build" "--disable-nls"
    "--sysconfdir=/etc" "--with-cache-dir=/var/cache/fontconfig"
    "--with-default-fonts=/usr/X11R7/lib/X11/fonts"
    "--with-add-fonts=/usr/pkg/share/fonts"
  ] [ expat freetype png zlib ]).overrideAttrs (old: {
    nativeBuildInputs = old.nativeBuildInputs ++ [ pkgs.gperf pkgs.python3 ];
    preConfigure = old.preConfigure + ''
      # Include PNG's private math dependency through FreeType's static metadata.
      export FREETYPE_LIBS="$(pkg-config --static --libs freetype2)"
    '';
    installFlags = [ "sysconfdir=$(out)/etc" "RUN_FC_CACHE_TEST=false" "fc_cachedir=$(TMPDIR)/fontconfig-cache" ];
  });
  jpeg = (cmakeLibrary sourcePkgs.libjpeg [
    "-DENABLE_SHARED=OFF" "-DENABLE_STATIC=ON" "-DWITH_TURBOJPEG=OFF"
  ] []).overrideAttrs (old: {
    nativeBuildInputs = old.nativeBuildInputs ++ [ pkgs.nasm ];
  });
  openjpeg = (cmakeLibrary sourcePkgs.openjpeg [ "-DBUILD_CODEC=OFF" ] []).overrideAttrs (_: {
    postPatch = lib.optionalString early ''
      substituteInPlace src/lib/openjp2/opj_includes.h \
        --replace-fail 'return lrintf(f);' 'return __builtin_lrintf(f);'
    '';
  });
  pdf = (cmakeLibrary sourcePkgs.poppler [
    "-DENABLE_UNSTABLE_API_ABI_HEADERS=ON" "-DFONT_CONFIGURATION=fontconfig"
    "-DENABLE_UTILS=OFF" "-DENABLE_CPP=OFF" "-DENABLE_GLIB=OFF"
    "-DENABLE_GOBJECT_INTROSPECTION=OFF" "-DENABLE_QT5=OFF" "-DENABLE_QT6=OFF"
    "-DBUILD_QT5_TESTS=OFF" "-DBUILD_QT6_TESTS=OFF" "-DBUILD_CPP_TESTS=OFF"
    "-DBUILD_MANUAL_TESTS=OFF" "-DENABLE_LCMS=OFF" "-DENABLE_LIBCURL=OFF"
    "-DENABLE_LIBTIFF=OFF" "-DENABLE_NSS3=OFF" "-DENABLE_GPGME=OFF"
  ] ([ zlib png freetype expat fontconfig jpeg openjpeg pkgs.boost ] ++ lib.optional legacy cxx)).overrideAttrs (old: {
    cmakeBuildType = "Release";
    patches = old.patches ++ [ ./poppler-static-fonts.patch ];
    postPatch = lib.optionalString early (import ./poppler-legacy-math.nix);
    preConfigure = old.preConfigure + lib.optionalString legacy ''
      cmakeFlagsArray+=(
        "-DCMAKE_CXX_FLAGS=${cflags} -stdlib=libstdc++ -pthread -fno-builtin-pow -fno-builtin-powf -nostdinc++ -isystem ${cxx}/include/c++ -isystem ${cxx}/include/c++/${target}${lib.optionalString early " -include ${./bsd-legacy-cxx.h}"}"
        "-DCMAKE_EXE_LINKER_FLAGS=${ldflags} -L${cxx}/lib"
      )
    '';
  });
  xml = cmakeLibrary sourcePkgs.libxml2 [
    "-DLIBXML2_WITH_PROGRAMS=OFF" "-DLIBXML2_WITH_TESTS=OFF"
    "-DLIBXML2_WITH_PYTHON=OFF" "-DLIBXML2_WITH_MODULES=OFF"
    "-DLIBXML2_WITH_ICONV=ON"
  ] [ iconv ];
  archive = cmakeLibrary sourcePkgs.libarchive [
    "-DENABLE_TAR=OFF" "-DENABLE_CPIO=OFF" "-DENABLE_CAT=OFF"
    "-DENABLE_UNZIP=OFF" "-DENABLE_TEST=OFF" "-DENABLE_INSTALL=ON"
    "-DENABLE_OPENSSL=OFF" "-DENABLE_MBEDTLS=OFF" "-DENABLE_NETTLE=OFF"
    "-DENABLE_CNG=OFF" "-DENABLE_LIBB2=OFF" "-DENABLE_LZ4=OFF"
    "-DENABLE_LZO=OFF" "-DENABLE_LZMA=OFF" "-DENABLE_ZSTD=OFF"
    "-DENABLE_BZip2=OFF" "-DENABLE_LIBXML2=OFF" "-DENABLE_EXPAT=OFF"
    "-DENABLE_WIN32_XMLLITE=OFF" "-DENABLE_PCREPOSIX=OFF"
    "-DENABLE_PCRE2POSIX=OFF" "-DENABLE_ZLIB=ON" "-DENABLE_ICONV=ON"
  ] [ zlib iconv ];
  brotli = (cmakeLibrary sourcePkgs.brotli [ "-DBROTLI_DISABLE_TESTS=ON" ] []).overrideAttrs (_: {
    postPatch = lib.optionalString early ''
      # This libm has log but not log2; the fallback still requires -lm.
      substituteInPlace CMakeLists.txt \
        --replace-fail 'add_definitions(-DBROTLI_HAVE_LOG2=0)' \
          'set(LIBM_LIBRARY "m")
    add_definitions(-DBROTLI_HAVE_LOG2=0)'
    '';
  });
  zstd = (cmakeLibrary sourcePkgs.zstd [
    "-DZSTD_BUILD_SHARED=OFF" "-DZSTD_BUILD_STATIC=ON"
    "-DZSTD_BUILD_PROGRAMS=OFF" "-DZSTD_BUILD_TESTS=OFF"
    "-DCMAKE_PROJECT_zstd_INCLUDE=${./zstd-store.cmake}"
  ] []).overrideAttrs (_: { cmakeDir = "../build/cmake"; });
  cares = cmakeLibrary sourcePkgs.c-ares [
    "-DCARES_SHARED=OFF" "-DCARES_STATIC=ON" "-DCARES_STATIC_PIC=ON"
    "-DCARES_BUILD_TOOLS=OFF" "-DCARES_BUILD_TESTS=OFF"
  ] [];
  nghttp2 = cmakeLibrary sourcePkgs.nghttp2 [
    "-DENABLE_LIB_ONLY=ON" "-DBUILD_STATIC_LIBS=ON" "-DENABLE_DOC=OFF"
  ] [];
  iconv = autotoolsLibrary pkgs.libiconvReal [] [];
  unistring = autotoolsLibrary sourcePkgs.libunistring
    [ "--with-libiconv-prefix=${iconv}" ] [ iconv ];
  idn2 = (autotoolsLibrary sourcePkgs.libidn2 [
    "--disable-doc" "--with-libiconv-prefix=${iconv}"
    "--with-libunistring-prefix=${unistring}"
  ] [ iconv unistring ]).overrideAttrs (_: {
    postPatch = ''
      substituteInPlace configure --replace-fail 'RANLIB -t' 'RANLIB'
    '';
    buildPhase = ''
      runHook preBuild
      make -j"$NIX_BUILD_CORES" -C gl
      make -j"$NIX_BUILD_CORES" -C unistring
      make -j"$NIX_BUILD_CORES" -C lib
      runHook postBuild
    '';
    installPhase = ''
      runHook preInstall
      make -C lib install
      install -Dm644 libidn2.pc "$out/lib/pkgconfig/libidn2.pc"
      runHook postInstall
    '';
  });
  regex = (import ./windows-regex.nix {
    inherit pkgs unistring;
    cross = { inherit compiler cxxCompiler target sdk tools cflags ldflags; };
  }).overrideAttrs (old: {
    preConfigure = lib.optionalString (!legacy) ''
      # Match the static UTF-8 decoder with its encoder in the C locale.
      export gl_cv_func_mbrtoc32_sanitycheck=no
      export gl_cv_func_c32rtomb_sanitycheck=no
    '' + old.preConfigure;
    postInstall = ''
      # sys/cdefs.h reserves __used as an attribute; retain the struct layout.
      substituteInPlace "$out/include/snajpagent-gnulib-regex.h" \
        --replace-fail '__REPB_PREFIX(used)' '__REPB_PREFIX(snag_used)'
    '';
  });
  networkLibraries = [ tls zlib brotli zstd cares nghttp2 iconv unistring idn2 ];
  curl = (cmakeLibrary sourcePkgs.curlMinimal ((import ./curl-protocols.nix pkgs.lib).cmake ++ [
    "-DBUILD_STATIC_LIBS=ON" "-DBUILD_CURL_EXE=OFF" "-DCURL_BUILD_EVERYTHING=OFF"
    "-DCURL_USE_MBEDTLS=ON" "-DCURL_USE_OPENSSL=OFF" "-DCURL_DEFAULT_SSL_BACKEND=mbedtls"
    "-DENABLE_ARES=ON" "-DUSE_NGHTTP2=ON" "-DUSE_LIBIDN2=ON"
    "-DCURL_ZLIB=ON" "-DCURL_BROTLI=ON" "-DCURL_ZSTD=ON"
    "-DCURL_USE_LIBPSL=OFF" "-DCURL_USE_LIBSSH2=OFF" "-DCURL_USE_LIBSSH=OFF"
    "-DCURL_CA_BUNDLE=none" "-DCURL_CA_PATH=none"
  ]) networkLibraries).overrideAttrs (old: {
    patches = (old.patches or []) ++ [ ./curl-mbedtls-write.patch ];
  });
in {
  inherit sdk target compiler tools cflags ldflags jansson tls curl regex unistring av pdf png freetype expat fontconfig jpeg openjpeg miniaudio xml archive iconv zlib cxx;
  application = { source, packageName, version, revision, debug ? false,
                  updateBase ? "", updateTarget ? "" }:
    let
      toolbox = import ./toolbox.nix {
        inherit pkgs source debug;
        platform = "NetBSD";
        cc = "${compiler} --target=${target} --sysroot=${sdk}";
        cflags = cflags + lib.optionalString early " -DSNAG_OLD_BSD";
        rustTarget = if legacy then null else "x86_64-unknown-netbsd";
      };
      vterm = cmakeLibrary (import ./libvterm-source.nix { inherit pkgs; })
      [ "-DSNAG_UNICODE_HEADER=${source}/src/unicode.h" ] [];
    in pkgs.stdenvNoCC.mkDerivation {
      pname = "${packageName}-netbsd-amd64";
      inherit version;
      src = source;
      outputs = [ "out" "debug" ];
      nativeBuildInputs = [ pkgs.pkg-config ];
      buildInputs = [ vterm libyaml jansson curl av xml archive ] ++ voiceRtc.dependencies ++ networkLibraries ++ [ regex ]
        ++ [ pdf png freetype expat fontconfig jpeg openjpeg ] ++ lib.optional legacy cxx;
      enableParallelBuilding = true;
      dontConfigure = true;
      dontStrip = true;
      preBuild = ''
        mkdir -p build
        ${pkgs.zstd}/bin/zstd -q -19 \
          ${pkgs.cacert}/etc/ssl/certs/ca-no-trust-rules-bundle.crt -o build/ca_bundle.zst
        od -An -v -t u1 build/ca_bundle.zst |
          sed -E 's/([0-9]+)/\1,/g' > build/ca_bundle.inc
        # NetBSD clang does not forward emulated TLS to LTO; pass it to LLD.
        # Keep application/Unicode libraries static with native OS runtimes.
        makeFlagsArray+=(
          'DEBUG=${if debug then "1" else "0"}'
          'WITH_SPICE=1'
          "SPICE_CFLAGS=$(pkg-config --cflags mbedcrypto)"
          "SPICE_LIBS=$(pkg-config --static --libs mbedcrypto)"
          'WITH_TLS=1'
          "TLS_CFLAGS=$(pkg-config --cflags mbedtls)"
          "TLS_LIBS=$(pkg-config --static --libs mbedtls mbedx509 mbedcrypto)"
          'WITH_SSH=1'
          "SSH_CFLAGS=-I${ssh}/include"
          "SSH_LIBS=${ssh}/lib/libssh.a $(pkg-config --static --libs mbedcrypto)"
          'WITH_VNC=1'
          "VNC_CFLAGS=$(pkg-config --cflags mbedcrypto libpng)"
          "VNC_LIBS=$(pkg-config --static --libs mbedcrypto libpng)"
          'WITH_VM=1' 'WITH_AV=1' 'WITH_PDF=1'
          'WITH_AUDIO_DEVICE=1'
          ${pkgs.lib.optionalString (updateBase != "") "'UPDATE_BASE_URL=${updateBase}' 'UPDATE_TARGET=${updateTarget}'"}
          'TOOLBOX_LIBS=${toolbox.libs}'
          'TARGET_OS=NetBSD'
          'WITH_OFFICE=0' 'WITH_OFFICE_COMMANDS=1'
          'HAVE_POPPLER_NEW_API=0'
          'HAVE_POPPLER_SUBSTREAM_UNIQUE_PTR=1'
          'CC=${compiler} --target=${target} --sysroot=${sdk}'
          'STRIP=${tools}/llvm-strip' 'OBJCOPY=${tools}/llvm-objcopy'
          'GIT_HEAD=${revision}' 'BUILD_VERSION=${version}'
          'CPPFLAGS=-D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -D_FILE_OFFSET_BITS=64 -Ibuild -DSNAJPAGENT_CA_BUNDLE=\"ca_bundle.inc\" -DSNAJPAGENT_STATIC_UTF8 -I${regex}/include -I${unistring}/include'
          'CFLAGS=-std=c11 ${cflags} ${if debug then "-Og -fno-omit-frame-pointer" else "-flto"} -Wall -Wextra -Wpedantic -Werror'
          'LDFLAGS=${ldflags} ${lib.optionalString legacy "-Wl,-mllvm,-emulated-tls"} ${pkgs.lib.optionalString (!debug) "-flto -Wl,--icf=safe"} -Wl,--gc-sections,--as-needed,-Bstatic'
          "VTERM_CFLAGS=-I${vterm}/include"
          "VTERM_LIBS=${vterm}/lib/libsnajpagent-vterm.a"
          "YAML_CFLAGS=-I${libyaml}/include"
          "YAML_LIBS=${libyaml}/lib/libyaml.a"
          "ZSTD_CFLAGS=-I${zstd}/include"
          "ZSTD_LIBS=${zstd}/lib/libzstd.a"
          "JANSSON_CFLAGS=$(pkg-config --cflags jansson)"
          "LDLIBS=-Wl,-Bstatic $(pkg-config --static --libs jansson) -L${regex}/lib -lsnagregex -L${unistring}/lib -lunistring"
          "AV_CFLAGS=$(pkg-config --cflags libavformat libavcodec libavutil libswresample libswscale)"
          "AV_LIBS=$(pkg-config --static --libs libavformat libavcodec libavutil libswresample libswscale | sed -E 's/-l?(-l?)?pthread//g')"
          "RTC_CFLAGS=${voiceRtc.cflags}"
          "AEC_CFLAGS=${voiceRtc.aecCflags}"
          "AEC_LIBS=${voiceRtc.aecLibs}"
          "RTC_LIBS=${voiceRtc.libs} ${cxx}/lib/libstdc++.a -Wl,-Bdynamic${lib.optionalString (!legacy) " -lstdc++"} -lm -lgcc_s -Wl,-Bstatic"
          'MINIAUDIO_CFLAGS=-isystem ${miniaudio}'
          'CXX=${cxxCompiler} --target=${target} --sysroot=${sdk}'
          'CXXFLAGS=-std=c++20 ${cflags} ${if legacy then "-nostdinc++ -isystem ${cxx}/include/c++ -isystem ${cxx}/include/c++/${target}" else "-stdlib=libstdc++"}${lib.optionalString early " -include ${./bsd-legacy-cxx.h}"} ${if debug then "-Og -fno-omit-frame-pointer" else "-flto"} -Wall -Wextra -Wpedantic -Werror'
          "PDF_CFLAGS=$(pkg-config --cflags poppler libpng | sed -E 's/(^| )-I/\1-isystem /g')"
          "PDF_LIBS=$(pkg-config --static --libs poppler libpng | sed -E 's/-l?(-l?)?pthread//g') ${cxx}/lib/libstdc++.a -Wl,-Bdynamic${lib.optionalString (!legacy) " -lstdc++"} -lm -lgcc_s -Wl,-Bstatic"
          "CURL_CFLAGS=$(pkg-config --cflags libcurl)"
          "CURL_LIBS=$(pkg-config --static --libs libcurl | sed -E 's/-l?(-l?)?pthread//g') -lutil -Wl,-Bdynamic -lpthread${lib.optionalString legacy " ${legacyRt}/lib/liblegacyrt.a"}"
        )
      '';
      installPhase = ''
        runHook preInstall
        mkdir -p "$out/bin" "$debug"
        cp ${packageName} "$out/bin/"
        cp ${if debug then "${packageName}" else "debug-${packageName}"} "$debug/"
        ln -s "$debug" "$out/bin/.debug"
        ${toolbox.install}
        runHook postInstall
      '';
    };
}
