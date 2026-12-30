#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a static applet archive in a fresh pinned BusyBox source tree."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess


ROOT = Path(__file__).resolve().parent


def replace(name, before, after):
    path = Path(name)
    text = path.read_text()
    if text.count(before) != 1:
        raise ValueError(f"unexpected {name}: {before}")
    path.write_text(text.replace(before, after))


def legacy():
    return "-DSNAG_OLD_BSD" in os.environ.get("BOX_CFLAGS", "")


def adapt(platform, rg):
    # BusyBox generates the applet table, prototypes, help and standalone shell
    # lookup from these directives. rg is an ordinary exec-only applet.
    if rg:
        Path("findutils/rg.c").write_text('''//applet:APPLET(rg, BB_DIR_USR_BIN, BB_SUID_DROP)
//usage:#define rg_trivial_usage "[OPTIONS] PATTERN [PATH...]"
//usage:#define rg_full_usage "\\n\\nSearch with ripgrep. See rg --help."
''')
        replace("libbb/appletlib.c", "&& applet_no != APPLET_NO_echo",
                "&& applet_no != APPLET_NO_echo && applet_no != APPLET_NO_rg")
    replace("libbb/appletlib.c", "int main(int argc UNUSED_PARAM, char **argv)",
            "int snag_busybox(int argc UNUSED_PARAM, char **argv)")
    with Path("include/libbb.h").open("a") as out:
        out.write("\nint snag_busybox(int, char **);\nint snag_is_applet(const char *);\n")
    with Path("libbb/appletlib.c").open("a") as out:
        out.write('''
int snag_is_applet(const char *name)
{
    return find_applet_by_name(name) >= 0;
}
''')
    replace("libbb/messages.c", '#define BB_EXTRA_VERSION " ("AUTOCONF_TIMESTAMP")"',
            '#define BB_EXTRA_VERSION ""')
    if platform == "Windows":
        # Do not let the port's environment variable disable bundled lookup.
        replace("libbb/appletlib.c", "getenv(BB_OVERRIDE_APPLETS)", "NULL")
        replace("libbb/appletlib.c", "#  elif ENABLE_PLATFORM_MINGW32 && (ENABLE_FEATURE_PREFER_APPLETS",
                "#  elif ENABLE_FEATURE_INSTALLER && ENABLE_PLATFORM_MINGW32 && (ENABLE_FEATURE_PREFER_APPLETS")
    else:
        # Upstream tar bypasses standalone lookup because xz and lzma
        # applets only decompress. Use our actual compressors when writing.
        replace("archival/tar.c", 'execlp(gzip, gzip, "-f", (char *)0);',
                'if (strcmp(gzip, "gzip") == 0 || strcmp(gzip, "bzip2") == 0)\n'
                '            BB_EXECLP(gzip, gzip, "-f", (char *)0);\n'
                '        else\n'
                '            execlp(gzip, gzip, "-f", (char *)0);')
    if platform not in ("Linux", "Android", "Windows"):
        if platform == "FreeBSD" or legacy():
            replace("coreutils/touch.c", '#include "libbb.h"', '#include "libbb.h"\n' +
                    (ROOT / "busybox-touch.h").read_text())
            replace("coreutils/touch.c", "utimensat(AT_FDCWD, *argv, timebuf,",
                    "bb_touch_times(-1, *argv, timebuf,")
            replace("coreutils/touch.c", "(opts & OPT_h) ? AT_SYMLINK_NOFOLLOW : 0", "opts & OPT_h")
            replace("coreutils/touch.c", "futimens(fd, timebuf)",
                    "bb_touch_times(fd, NULL, timebuf, 0)")
        # Neither /sys nor sched_getaffinity is portable to BSD.
        nproc = Path("coreutils/nproc.c")
        text = nproc.read_text()
        nproc.write_text(text[:text.index("\tif (opts & (1 << 1))")] +
                         "    count = sysconf(opts & (1 << 1) ? _SC_NPROCESSORS_CONF : "
                         "_SC_NPROCESSORS_ONLN);\n#endif\n" + text[text.index("\tIF_LONG_OPTS(count"):])
        # ash may run a second applet without exec. BSD getopt also has
        # private state; unlike Linux, optind=0 can parse argv[0] as data.
        replace("include/libbb.h", "#define GETOPT_RESET() (optind = 0)",
                "#define GETOPT_RESET() (optreset = 1, optind = 1)")
        replace("libbb/Kbuild.src", "lib-y += alloc_affinity.o", "")
        replace("include/platform.h", "# include <sys/resource.h>  /* rlimit */",
                "# include <sys/types.h>\n# include <sys/time.h>\n# include <sys/resource.h>")
        replace("include/platform.h", "#ifndef HAVE_DPRINTF", "#include <stdlib.h>\n"
                "#include <string.h>\n" + (ROOT / "busybox-compat.h").read_text() +
                "\n#ifndef HAVE_DPRINTF")
        replace("include/libbb.h", "#include <ctype.h>",
                "#include <ctype.h>\n#include <arpa/inet.h>")
        replace("libbb/Kbuild.src", "lib-y += getpty.o", "")
        replace("coreutils/ls.c", "blkcnt_t  dn_blocks;", "int64_t   dn_blocks;")
        replace("libbb/xfuncs_printf.c", "MAP_ANONYMOUS", "MAP_ANON")
        replace("libbb/poll_with_signals.c",
                "n = ppoll(pfd, 1, timeout >= 0 ? &tv : NULL, &orig_mask);",
                """/* Recheck pending signals on systems without ppoll. */
    sigprocmask2(SIG_SETMASK, &orig_mask);
    do {
        n = poll(pfd, 1, timeout < 0 || timeout > 100 ? 100 : timeout);
        if (n != 0)
            break;
        if (bb_got_signal)
            goto eintr;
        if (timeout >= 0)
            timeout = timeout > 100 ? timeout - 100 : 0;
    } while (timeout != 0);""")
        if platform in ("Darwin", "FreeBSD") or legacy():
            with Path("include/libbb.h").open("a") as out:
                for field in ("st_atim", "st_mtim", "st_ctim"):
                    out.write(f"\n#define {field} {field}espec\n")
        replace("include/libbb.h", "#if __GNUC_PREREQ(5,0)\n/* Since musl",
                "#if 1\n/* Since musl")
        replace("include/libbb.h", "extern const char bb_busybox_exec_path[] ALIGN1;",
                "extern const char *bb_busybox_exec_path;\n"
                "int snag_applet_exec(char *const[], char *const[]);")
        replace("include/libbb.h", "execlp(bb_busybox_exec_path, cmd, __VA_ARGS__)",
                'execl(bb_busybox_exec_path, bb_busybox_exec_path, "busybox", cmd, __VA_ARGS__)')
        replace("shell/ash.c", "execve(bb_busybox_exec_path, argv, envp);",
                "snag_applet_exec(argv, envp);")
        replace("shell/ash.c", " repeat:\n#ifdef SYSV",
                " repeat:\n    if (cmd == bb_busybox_exec_path) {\n"
                "        snag_applet_exec(argv, envp);\n        return;\n    }\n#ifdef SYSV")
        replace("libbb/executable.c", "execvp(bb_busybox_exec_path, argv);",
                "return snag_applet_exec(argv, environ);")
        with Path("libbb/executable.c").open("a") as out:
            out.write((ROOT / "busybox-exec.c").read_text())
        replace("libbb/messages.c", "const char bb_busybox_exec_path[] ALIGN1 = "
                "CONFIG_BUSYBOX_EXEC_PATH;", "const char *bb_busybox_exec_path;")


def configure(platform, make):
    windows = platform == "Windows"
    enable = set("""
        FEATURE_PREFER_APPLETS FEATURE_SH_STANDALONE FEATURE_SH_NOFORK
        FEATURE_VERSION FEATURE_COMPRESS_USAGE FEATURE_VERBOSE_USAGE
        FEATURE_TAB_COMPLETION FEATURE_EDITING_VI FEATURE_GZIP_LEVELS FEATURE_SORT_BIG FEATURE_SORT_OPTIMIZE_MEMORY
        UNICODE_SUPPORT UNICODE_COMBINING_WCHARS UNICODE_WIDE_WCHARS UNICODE_PRESERVE_BROKEN
        DESKTOP LONG_OPTS LFS ASH_BASH_COMPAT ASH_CMDCMD BASH_IS_NONE
    """.split())
    # Never install system commands, consult /etc/busybox.conf or select ash for bash.
    disable = set("""
        FEATURE_INSTALLER FEATURE_SUID FEATURE_SUID_CONFIG BASH_IS_ASH BASH_IS_HUSH
        FEATURE_RESOURCES FEATURE_FAIL_IF_UTF8_MANIFEST_UNSUPPORTED FEATURE_WGET_HTTPS SSL_CLIENT SSL_SERVER
        SU LOGIN PASSWD VLOCK CRONTAB WALL INIT LINUXRC GETTY TELNETD
        TC PSCAN TFTP TFTPD NC NETCAT FTPD TCPSVD UDPSVD TELNET
    """.split())
    if windows:
        disable.add("WGET")  # The port lacks a certificate-verifying backend.
        target = "mingw64a" if os.environ.get("ARCH") == "arm64" else "mingw64"
        config = Path(f"configs/{target}_defconfig").read_text()
    else:
        subprocess.run(make + ["defconfig"], check=True, stdout=subprocess.DEVNULL)
        config = Path(".config").read_text()
        enable.update("AR FEATURE_AR_CREATE FEATURE_TAR_LONG_OPTIONS TREE".split())
        if platform == "Android":
            disable.update("""
                LOADFONT SETFONT FEATURE_UTMP FEATURE_WTMP USE_BB_CRYPT_YES HOSTID
                ADJTIMEX CONSPY RUNLEVEL ETHER_WAKE IFCONFIG ARP IFENSLAVE MOUNT HUSH SHELL_HUSH
                FSCK_MINIX MKFS_MINIX IPCRM IPCS FEATURE_MTAB_SUPPORT SWAPON SWAPOFF
            """.split())
        if platform == "Darwin":
            # The optimized x86 assembly uses ELF section directives.
            disable.update(("SHA1_HWACCEL", "SHA256_HWACCEL"))
        if platform not in ("Linux", "Android"):
            # Keep the full set of portable utilities and subfeatures, without
            # kernel, /proc, mount table or device-management dependencies.
            groups = {"coreutils", "debianutils", "editors", "findutils", "archival", "shell"}
            keep = set("""
                ASCII BC DC HEXEDIT LESS STRINGS TIME TREE TS TTYSIZE CAL FLOCK GETOPT XXD
                HEXDUMP HD MORE RENICE REV SETSID UUIDGEN CLEAR RESET KILL KILLALL WATCH
                HOSTNAME PRINTF REALPATH BUSYBOX DNSDOMAINNAME MAN
                IPCALC SCRIPTREPLAY WGET
            """.split())
            for path in Path().glob("**/*.c"):
                if path.parent.name not in groups:
                    names = re.findall(r"^//applet:IF_(\w+)\(", path.read_text(encoding="latin-1"), re.M)
                    disable.update(set(names) - keep)
            disable.update("""
                FEATURE_UTMP FEATURE_WTMP USE_BB_PWD_GRP USE_BB_SHADOW USE_BB_CRYPT
                FEATURE_SHADOWPASSWDS START_STOP_DAEMON DF DPKG RPM HOSTID USERS W WHO
                FEATURE_STAT_FILESYSTEM FEATURE_FIND_CONTEXT HUSH SHELL_HUSH FEATURE_USE_SENDFILE
                FEATURE_SYNC_FANCY KILLALL
            """.split())
            if platform == "NetBSD" or legacy():
                disable.add("FEATURE_GETOPT_LONG")  # No getopt_long_only.
            if legacy():
                disable.update(("LOGNAME", "NPROC"))
    changes = {key: "y" for key in enable}
    changes.update({key: "n" for key in disable})
    if platform == "Darwin":
        changes["SHA1_SMALL"] = "1"
    changes["CROSS_COMPILER_PREFIX"] = '""'
    changes["EXTRA_CFLAGS"] = '""'
    lines = []
    for line in config.splitlines():
        match = re.match(r"(?:# )?CONFIG_(\w+)(?:=| is not set)", line)
        if match and match[1] in changes:
            key = match[1]
            val = changes[key]
            line = f"# CONFIG_{key} is not set" if val == "n" else f"CONFIG_{key}={val}"
        lines.append(line)
    Path(".config").write_text("\n".join(lines) + "\n")
    subprocess.run(make + ["oldconfig"], input=b"\n" * len(lines),
                   stdout=subprocess.DEVNULL, check=True)
    config = Path(".config").read_text()
    for key in ("FEATURE_INSTALLER", "FEATURE_SUID", "FEATURE_WGET_HTTPS", "BASH_IS_ASH"):
        if f"CONFIG_{key}=y\n" in config:
            raise ValueError(f"unsafe {key}")
    if "CONFIG_WGET=y\n" in config and "CONFIG_FEATURE_WGET_OPENSSL=y\n" not in config:
        raise ValueError("wget requires a verifying HTTPS backend")
    for key in ("FEATURE_SH_STANDALONE", "FEATURE_SH_NOFORK", "FEATURE_PREFER_APPLETS",
                "SH_IS_ASH", "BUSYBOX", "GREP", "FIND", "SED", "AWK", "TAR", "GZIP", "SORT"):
        if f"CONFIG_{key}=y\n" not in config:
            raise ValueError(f"missing {key}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("platform")
    parser.add_argument("--rg", action="store_true")
    args = parser.parse_args()
    platform = args.platform
    make = ["make", "HOSTCC=" + os.environ.get("HOST_CC", "cc"),
            "CC=" + os.environ["CC"], "AR=" + os.environ["AR"], "CROSS_COMPILE="]
    adapt(platform, args.rg)
    configure(platform, make)
    # Retain Kbuild's object selection and generated headers. applets/applets.o
    # is the shared library launcher and never belongs in the static archive.
    with Path("Makefile").open("a") as out:
        out.write("\nsnag-archive: $(busybox-dirs)\n")
    flags = "-g -ffunction-sections -fdata-sections -fno-strict-aliasing "
    flags += os.environ.get("BOX_CFLAGS", "")
    subprocess.run(make + ["-k", "-j" + os.environ.get("NIX_BUILD_CORES", "4"),
                           "CONFIG_EXTRA_CFLAGS=" + flags, "cmd_link_o_target=:",
                           "snag-archive"], check=True)
    objects = sorted(str(path) for path in Path().glob("**/*.o")
                     if path.parts[0] not in ("scripts", "applets") and path.name != "built-in.o")
    subprocess.run(shlex.split(os.environ["AR"]) + ["rcs", "libbusybox.a", *objects], check=True)


if __name__ == "__main__":
    main()
