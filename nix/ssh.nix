# SPDX-License-Identifier: GPL-2.0-only
{ pkgs, tls, cmakeLibrary, win32 ? false, bsd ? false, oldNet ? false, oldOpen ? false, oldFree ? false }:
let
  source = {
    pname = "libssh";
    version = "0.12.2";
    src = pkgs.fetchurl {
      url = "https://www.libssh.org/files/0.12/libssh-0.12.2.tar.xz";
      sha256 = "49560f677d96e3706a904ac2de1116e25f3680937d51e5c92198fcba4a1c1e9f";
    };
  };
in (cmakeLibrary source [
  "-DBUILD_SHARED_LIBS=OFF" "-DWITH_MBEDTLS=ON" "-DWITH_SFTP=ON"
  "-DWITH_EXAMPLES=OFF" "-DWITH_SERVER=OFF" "-DWITH_GSSAPI=OFF"
  "-DWITH_NACL=OFF" "-DWITH_PCAP=OFF" "-DWITH_ZLIB=OFF"
  "-DWITH_SYMBOL_VERSIONING=OFF" "-DWITH_DEBUG_CALLTRACE=OFF"
] [ tls ]).overrideAttrs (old: {
  postPatch = (old.postPatch or "") + pkgs.lib.optionalString win32 ''
    # The worker passes UTF-8 filenames. Never look up a different pin file
    # via the system ANSI code page. Endpoints do not accept zone IDs.
    substituteInPlace src/misc.c \
      --replace-fail 'rc = if_nametoindex(network_interface + 1);' 'rc = 0;' \
      --replace-fail 'if (_access(file, 4) < 0)' \
        'wchar_t path[32768];
         if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, file, -1, path, 32768) ||
             _waccess(path, 4) < 0)' \
      --replace-fail 'fd = open(filename, O_RDONLY);' \
        'wchar_t path[32768];
         if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, filename, -1, path, 32768))
             return NULL;
         fd = _wopen(path, O_RDONLY);'
  '' + pkgs.lib.optionalString bsd ''
    # BSD net/if.h expects sys/socket.h to precede it.
    sed -i '/include <net\/if.h>/i #include <sys/types.h>\n#include <sys/socket.h>' \
      src/config.c src/misc.c
  '' + pkgs.lib.optionalString oldOpen ''
    # OpenBSD 3.5 lacks the C99 format macros.
    cat >> config.h.cmake <<'EOF'
    #include <sys/types.h>
    #include <inttypes.h>
    #ifndef PRIu32
    #define PRIu32 __UINT32_FMTu__
    #define PRIu64 __UINT64_FMTu__
    #define PRIx32 __UINT32_FMTx__
    #endif
    EOF
  '' + pkgs.lib.optionalString (oldFree || oldNet || oldOpen) ''
    # Older headers lack strnlen. Use a bounded scan for the two callers.
    cat > bounded.h <<'EOF'
    #include <stddef.h>
    static size_t bounded_length(const char *s, size_t max)
    {
        size_t n = 0;
        while (n < max && s[n]) ++n;
        return n;
    }
    EOF
    sed -i '1i #include "../bounded.h"' src/pki_mbedcrypto.c
    sed -i 's/strnlen(/bounded_length(/g' src/pki_mbedcrypto.c
  '' + pkgs.lib.optionalString (oldNet || oldOpen) ''
    # No getpwuid_r on these releases. The SSH worker is single-threaded.
    substituteInPlace src/misc.c \
      --replace-fail 'rc = getpwuid_r(getuid(), &pwd, buf, NSS_BUFLEN_PASSWD, &pwdbuf);' \
        'pwdbuf = getpwuid(getuid()); rc = pwdbuf == NULL; if (!rc) pwd = *pwdbuf;' \
      --replace-fail 'char buf[NSS_BUFLEN_PASSWD];' ""
  '' + pkgs.lib.optionalString oldNet ''
    substituteInPlace src/misc.c \
      --replace-fail 'rv = strerror_r(err_num, buf, buflen);' \
        'rv = snprintf(buf, buflen, "%s", strerror(err_num));'
  '';
})
