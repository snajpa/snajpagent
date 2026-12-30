# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, sourcePkgs ? pkgs.pkgsStatic }:
let
  lib = pkgs.lib;
  api = "28";
  # License acceptance is supplied explicitly by the caller, never by a recipe.
  composition = pkgs.androidenv.composeAndroidPackages {
    includeNDK = true;
    ndkVersion = "27.0.12077973";
  };
  ndk = "${composition.ndk-bundle}/libexec/android-sdk/ndk-bundle";
  tools = "${ndk}/toolchains/llvm/prebuilt/linux-x86_64/bin";
  compiler = "${tools}/aarch64-linux-android${api}-clang";
  compilerCxx = "${tools}/aarch64-linux-android${api}-clang++";
  cflags = "-Os -g -fPIC -fstack-protector-strong -D_FORTIFY_SOURCE=2";
  ldflags = "-Wl,-z,max-page-size=16384,-z,relro,-z,now,-z,noexecstack";
  cmakeLibrary = package: flags: dependencies:
    pkgs.stdenvNoCC.mkDerivation {
      pname = "${package.pname}-android-arm64";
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
          "-DCMAKE_CXX_FLAGS=${cflags}"
          "-DCMAKE_EXE_LINKER_FLAGS=${ldflags}"
          "-DCMAKE_SHARED_LINKER_FLAGS=${ldflags}"
        )
      '';
      cmakeFlags = [
        "-DCMAKE_SYSTEM_NAME=Android"
        "-DCMAKE_TOOLCHAIN_FILE=${ndk}/build/cmake/android.toolchain.cmake"
        "-DANDROID_ABI=arm64-v8a"
        "-DANDROID_PLATFORM=android-${api}"
        "-DANDROID_STL=c++_static"
        "-DCMAKE_SYSTEM_VERSION=${api}"
        "-DCMAKE_ANDROID_ARCH_ABI=arm64-v8a"
        "-DCMAKE_ANDROID_NDK=${ndk}"
        "-DCMAKE_ANDROID_STL_TYPE=c++_static"
        "-DCMAKE_AR=${tools}/llvm-ar"
        "-DCMAKE_RANLIB=${tools}/llvm-ranlib"
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.10"
        "-DCMAKE_PREFIX_PATH=${lib.concatStringsSep ";" dependencies}"
        "-DCMAKE_FIND_ROOT_PATH=${lib.concatStringsSep ";" dependencies}"
        "-DCMAKE_INSTALL_LIBDIR=lib"
        "-DCMAKE_INSTALL_INCLUDEDIR=include"
        "-DCMAKE_INSTALL_BINDIR=bin"
        "-DBUILD_SHARED_LIBS=OFF"
        "-DBUILD_TESTING=OFF"
      ] ++ flags;
    };
  autotoolsLibrary = package: flags: dependencies:
    pkgs.stdenvNoCC.mkDerivation {
      pname = "${package.pname}-android-arm64";
      inherit (package) version src;
      nativeBuildInputs = [ pkgs.pkg-config pkgs.perl pkgs.texinfo ];
      patches = package.patches or [];
      buildInputs = dependencies;
      strictDeps = true;
      enableParallelBuilding = true;
      dontStrip = true;
      configurePlatforms = [];
      configureFlags = [
        "--build=${pkgs.stdenv.buildPlatform.config}"
        "--host=aarch64-linux-android"
        "--disable-shared"
        "--enable-static"
        "--with-pic"
        "--disable-dependency-tracking"
      ] ++ flags;
      preConfigure = ''
        export CC="${compiler}"
        export CXX="${compilerCxx}"
        export AR=${tools}/llvm-ar RANLIB=${tools}/llvm-ranlib NM=${tools}/llvm-nm
        export STRIP=${tools}/llvm-strip
        export LD=${tools}/ld.lld
        export CFLAGS='${cflags}' CXXFLAGS='${cflags}' LDFLAGS='${ldflags}'
        export PKG_CONFIG_PATH=
        export PKG_CONFIG_LIBDIR=${lib.escapeShellArg
          (lib.concatMapStringsSep ":" (dep: "${dep}/lib/pkgconfig") dependencies)}
      '';
    };
  miniaudio = import ./miniaudio-source.nix { inherit pkgs; };
  voice = import ./voice-rtc-cross.nix {
    inherit pkgs sourcePkgs cmakeLibrary autotoolsLibrary tls;
  };
  libyaml = cmakeLibrary sourcePkgs.libyaml [
    "-DBUILD_SHARED_LIBS=OFF" "-DBUILD_TESTING=OFF"
  ] [];
  jansson = cmakeLibrary sourcePkgs.jansson [
    "-DJANSSON_BUILD_SHARED_LIBS=OFF" "-DJANSSON_BUILD_DOCS=OFF"
    "-DJANSSON_WITHOUT_TESTS=ON" "-DJANSSON_EXAMPLES=OFF"
  ] [];
  tls = (cmakeLibrary sourcePkgs.mbedtls [
    "-DUSE_SHARED_MBEDTLS_LIBRARY=OFF" "-DENABLE_PROGRAMS=OFF"
    "-DENABLE_TESTING=OFF" "-DGEN_FILES=OFF"
  ] []).overrideAttrs (_: {
    postPatch = ''
      perl scripts/config.pl set MBEDTLS_THREADING_C
      perl scripts/config.pl set MBEDTLS_THREADING_PTHREAD
      perl scripts/config.pl set MBEDTLS_SSL_DTLS_SRTP
    '';
  });
  zlib = cmakeLibrary sourcePkgs.zlib [
    "-DZLIB_BUILD_SHARED=OFF" "-DZLIB_BUILD_STATIC=ON" "-DZLIB_BUILD_TESTING=OFF"
  ] [];
  av = pkgs.stdenvNoCC.mkDerivation {
    pname = "ffmpeg-headless-android-arm64";
    inherit (sourcePkgs.ffmpeg_8) version src;
    patches = sourcePkgs.ffmpeg_8.patches;
    nativeBuildInputs = [ pkgs.pkg-config pkgs.perl pkgs.stdenv.cc ];
    buildInputs = [ zlib ];
    strictDeps = true;
    enableParallelBuilding = true;
    dontStrip = true;
    configurePlatforms = [];
    configureFlags = [
      "--enable-cross-compile" "--target-os=android" "--arch=aarch64"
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
        "--cc=${compiler}"
        "--cxx=${compilerCxx}"
        "--ar=${tools}/llvm-ar" "--ranlib=${tools}/llvm-ranlib"
        "--nm=${tools}/llvm-nm" "--strip=${tools}/llvm-strip"
        "--extra-cflags=${cflags}" "--extra-ldflags=${ldflags}"
      )
    '';
  };
  png = cmakeLibrary sourcePkgs.libpng [
    "-DPNG_SHARED=OFF" "-DPNG_STATIC=ON" "-DPNG_TESTS=OFF" "-DPNG_TOOLS=OFF"
  ] [ zlib ];
  freetype = cmakeLibrary sourcePkgs.freetype [
    "-DFT_DISABLE_BZIP2=ON" "-DFT_DISABLE_BROTLI=ON" "-DFT_DISABLE_HARFBUZZ=ON"
    "-DFT_REQUIRE_ZLIB=ON" "-DFT_REQUIRE_PNG=ON"
  ] [ zlib png ];
  expat = cmakeLibrary sourcePkgs.expat [
    "-DEXPAT_SHARED_LIBS=OFF" "-DEXPAT_BUILD_TOOLS=OFF"
    "-DEXPAT_BUILD_EXAMPLES=OFF" "-DEXPAT_BUILD_TESTS=OFF" "-DEXPAT_BUILD_DOCS=OFF"
  ] [];
  fontconfig = (autotoolsLibrary sourcePkgs.fontconfig [
    "--disable-docs" "--disable-docbook" "--disable-cache-build" "--disable-nls"
    "--sysconfdir=/system/etc" "--with-default-fonts=/system/fonts"
  ] [ expat freetype png zlib ]).overrideAttrs (old: {
    patches = old.patches ++ [ ./fontconfig-macos-fallback.patch ];
    nativeBuildInputs = old.nativeBuildInputs ++ [ pkgs.gperf pkgs.python3 ];
    installFlags = [ "sysconfdir=$(out)/etc" "RUN_FC_CACHE_TEST=false" "fc_cachedir=$(TMPDIR)/fontconfig-cache" ];
  });
  jpeg = cmakeLibrary sourcePkgs.libjpeg [
    "-DENABLE_SHARED=OFF" "-DENABLE_STATIC=ON" "-DWITH_TURBOJPEG=OFF"
  ] [];
  openjpeg = cmakeLibrary sourcePkgs.openjpeg [ "-DBUILD_CODEC=OFF" ] [];
  pdf = (cmakeLibrary sourcePkgs.poppler [
    "-DENABLE_UNSTABLE_API_ABI_HEADERS=ON" "-DFONT_CONFIGURATION=fontconfig" "-DENABLE_BOOST=OFF"
    "-DENABLE_UTILS=OFF" "-DENABLE_CPP=OFF" "-DENABLE_GLIB=OFF"
    "-DENABLE_GOBJECT_INTROSPECTION=OFF" "-DENABLE_QT5=OFF" "-DENABLE_QT6=OFF"
    "-DBUILD_QT5_TESTS=OFF" "-DBUILD_QT6_TESTS=OFF" "-DBUILD_CPP_TESTS=OFF"
    "-DBUILD_MANUAL_TESTS=OFF" "-DENABLE_LCMS=OFF" "-DENABLE_LIBCURL=OFF"
    "-DENABLE_LIBTIFF=OFF" "-DENABLE_NSS3=OFF" "-DENABLE_GPGME=OFF"
  ] [ zlib png freetype expat fontconfig jpeg openjpeg ]).overrideAttrs (old: {
    cmakeBuildType = "Release";
    patches = old.patches ++ [ ./poppler-static-fonts.patch ];
  });
  brotli = cmakeLibrary sourcePkgs.brotli [ "-DBROTLI_DISABLE_TESTS=ON" ] [];
  zstd = (cmakeLibrary sourcePkgs.zstd [
    "-DZSTD_BUILD_SHARED=OFF" "-DZSTD_BUILD_STATIC=ON"
    "-DZSTD_BUILD_PROGRAMS=OFF" "-DZSTD_BUILD_TESTS=OFF"
  ] []).overrideAttrs (_: { cmakeDir = "../build/cmake"; });
  # Resolve names through Android (Private DNS, VPN and network changes).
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
    cross = {
      inherit compiler tools cflags ldflags;
      cxxCompiler = compilerCxx;
      target = "aarch64-linux-android${api}";
      sdk = "${tools}/../sysroot";
    };
  }).overrideAttrs (_: {
    postInstall = ''
      # Bionic sys/cdefs.h also reserves __used as an attribute macro.
      substituteInPlace "$out/include/snajpagent-gnulib-regex.h" \
        --replace-fail '__REPB_PREFIX(used)' '__REPB_PREFIX(snag_used)'
    '';
  });
  networkLibraries = [ tls zlib brotli zstd nghttp2 iconv unistring idn2 ];
  curl = (cmakeLibrary sourcePkgs.curlMinimal [
    "-DBUILD_STATIC_LIBS=ON" "-DBUILD_CURL_EXE=OFF" "-DCURL_BUILD_EVERYTHING=OFF"
    "-DCURL_USE_MBEDTLS=ON" "-DCURL_USE_OPENSSL=OFF" "-DCURL_DEFAULT_SSL_BACKEND=mbedtls"
    "-DENABLE_ARES=OFF" "-DENABLE_THREADED_RESOLVER=ON" "-DUSE_NGHTTP2=ON" "-DUSE_LIBIDN2=ON"
    "-DCURL_ZLIB=ON" "-DCURL_BROTLI=ON" "-DCURL_ZSTD=ON"
    "-DCURL_USE_LIBPSL=OFF" "-DCURL_USE_LIBSSH2=OFF" "-DCURL_USE_LIBSSH=OFF"
    "-DCURL_DISABLE_LDAP=ON" "-DCURL_DISABLE_LDAPS=ON"
    "-DCURL_CA_BUNDLE=none" "-DCURL_CA_PATH=none"
  ] networkLibraries).overrideAttrs (old: {
    patches = (old.patches or []) ++ [ ./curl-mbedtls-write.patch ];
  });
in {
  inherit ndk api compiler tools jansson tls curl av pdf voice;
  application = { source, packageName, version, revision, debug ? false,
                  updateBase ? "", updateTarget ? "" }:
    let
      toolbox = import ./toolbox.nix {
        inherit pkgs source debug;
        platform = "Android";
        cc = compiler;
        inherit cflags;
        rustTarget = "aarch64-linux-android";
      };
      vterm = cmakeLibrary (import ./libvterm-source.nix { inherit pkgs; })
        [ "-DSNAG_UNICODE_HEADER=${source}/src/unicode.h" ] [];
      deps = [ vterm libyaml jansson curl regex av pdf png freetype expat fontconfig jpeg openjpeg ]
        ++ voice.dependencies ++ networkLibraries;
    in pkgs.stdenvNoCC.mkDerivation {
      pname = "${packageName}-android-arm64";
      inherit version;
      src = source;
      outputs = [ "out" "debug" ];
      nativeBuildInputs = [ pkgs.pkg-config ];
      buildInputs = deps;
      enableParallelBuilding = true;
      dontConfigure = true;
      dontStrip = true;
      preBuild = ''
        mkdir -p build
        ${pkgs.zstd}/bin/zstd -q -19 \
          ${pkgs.cacert}/etc/ssl/certs/ca-no-trust-rules-bundle.crt -o build/ca_bundle.zst
        od -An -v -t u1 build/ca_bundle.zst |
          sed -E 's/([0-9]+)/\1,/g' > build/ca_bundle.inc
        export PKG_CONFIG_PATH=
        export PKG_CONFIG_LIBDIR=${lib.escapeShellArg
          (lib.concatMapStringsSep ":" (dep: "${dep}/lib/pkgconfig") deps)}
        makeFlagsArray+=(
          'DEBUG=${if debug then "1" else "0"}'
          ${lib.optionalString (updateBase != "") "'UPDATE_BASE_URL=${updateBase}' 'UPDATE_TARGET=${updateTarget}'"}
          'TOOLBOX_LIBS=${toolbox.libs}'
          'TARGET_OS=Linux' 'CC=${compiler}' 'CXX=${compilerCxx}'
          'WITH_SPICE=1'
          "SPICE_CFLAGS=$(pkg-config --cflags mbedcrypto)"
          "SPICE_LIBS=$(pkg-config --static --libs mbedcrypto)"
          'WITH_TLS=1'
          "TLS_CFLAGS=$(pkg-config --cflags mbedtls)"
          "TLS_LIBS=$(pkg-config --static --libs mbedtls mbedx509 mbedcrypto)"
          'WITH_VNC=1'
          "VNC_CFLAGS=$(pkg-config --cflags mbedcrypto libpng)"
          "VNC_LIBS=$(pkg-config --static --libs mbedcrypto libpng)"
          'WITH_VM=1' 'WITH_AV=1' 'WITH_PDF=1' 'WITH_AUDIO_DEVICE=1'
          'HAVE_POPPLER_SUBSTREAM_UNIQUE_PTR=1'
          'VTERM_CFLAGS=-I${vterm}/include'
          'VTERM_LIBS=${vterm}/lib/libsnajpagent-vterm.a'
          'MINIAUDIO_CFLAGS=-isystem ${miniaudio} -DMA_ENABLE_ONLY_SPECIFIC_BACKENDS -DMA_ENABLE_AAUDIO'
          'RTC_CFLAGS=${voice.cflags}' 'RTC_LIBS=${voice.libs} -lc++_static -lc++abi'
          'AEC_CFLAGS=${voice.aecCflags}' 'AEC_LIBS=${voice.aecLibs}'
          # Keep AAudio loaded after miniaudio closes the last device. Android's
          # Binder pool can still call into the library during idle teardown.
          'AUDIO_DEVICE_LIBS=-ldl -lm -llog -landroid -Wl,--no-as-needed -laaudio -Wl,--as-needed'
          "AV_CFLAGS=$(pkg-config --cflags libavformat libavcodec libavutil libswresample libswscale)"
          "AV_LIBS=$(pkg-config --static --libs libavformat libavcodec libavutil libswresample libswscale)"
          "PDF_CFLAGS=$(pkg-config --cflags poppler libpng | sed -E 's/(^| )-I/\1-isystem /g')"
          "PDF_LIBS=$(pkg-config --static --libs poppler libpng | sed 's/-l-pthread/-pthread/g') -lc++_static -lc++abi"
          'WITH_OFFICE=0' 'WITH_OFFICE_COMMANDS=1'
          'STRIP=${tools}/llvm-strip' 'OBJCOPY=${tools}/llvm-objcopy'
          'GIT_HEAD=${revision}' 'BUILD_VERSION=${version}'
          'CPPFLAGS=-D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -D_FILE_OFFSET_BITS=64 -Ibuild -I${regex}/include -I${unistring}/include -DSNAJPAGENT_CA_BUNDLE=\"ca_bundle.inc\"'
          'CFLAGS=-std=c11 ${if debug then "-Og -g -fno-omit-frame-pointer" else cflags + " -flto -ffunction-sections -fdata-sections"} -Wall -Wextra -Wpedantic -Werror'
          'LDFLAGS=-pie ${ldflags} ${lib.optionalString (!debug) "-flto -Wl,--gc-sections"}'
          "YAML_CFLAGS=-I${libyaml}/include"
          "YAML_LIBS=${libyaml}/lib/libyaml.a"
          "ZSTD_CFLAGS=-I${zstd}/include"
          "ZSTD_LIBS=${zstd}/lib/libzstd.a"
          "JANSSON_CFLAGS=$(pkg-config --cflags jansson)"
          "LDLIBS=$(pkg-config --static --libs jansson) -L${regex}/lib -lsnagregex -L${unistring}/lib -lunistring"
          "CURL_CFLAGS=$(pkg-config --cflags libcurl)"
          "CURL_LIBS=$(pkg-config --static --libs libcurl | sed 's/-l-pthread/-pthread/g')"
        )
      '';
      installPhase = ''
        runHook preInstall
        mkdir -p "$out/bin" "$debug"
        cp ${packageName} "$out/bin/"
        cp ${if debug then packageName else "debug-${packageName}"} "$debug/"
        ln -s "$debug" "$out/bin/.debug"
        ${toolbox.install}
        runHook postInstall
      '';
    };
}
