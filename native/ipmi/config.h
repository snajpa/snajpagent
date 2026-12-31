/* SPDX-License-Identifier: GPL-2.0-only */
/* Build configuration for the selected IPMItool library sources. */
#ifndef SNAG_IPMITOOL_CONFIG_H
#define SNAG_IPMITOOL_CONFIG_H
#define HAVE_CONFIG_H 1
#define HAVE_PRAGMA_PACK 1
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <time.h>
#define gmtime_r(t, result) gmtime_s(result, t)
#define localtime_r(t, result) localtime_s(result, t)
/* The embedded library logs to stderr only. */
#define LOG_EMERG 0
#define LOG_ALERT 1
#define LOG_CRIT 2
#define LOG_ERR 3
#define LOG_WARNING 4
#define LOG_NOTICE 5
#define LOG_INFO 6
#define LOG_DEBUG 7
#define openlog(...) ((void)0)
#define syslog(...) ((void)0)
#define closelog() ((void)0)
#else
#define HAVE_TERMIOS_H 1
#define HAVE_PATHS_H 1
#include <unistd.h>
/* Some system headers hide the declaration under strict POSIX flags. */
extern char *getpass(const char *);
#endif
#include <strings.h>
#include <string.h>
#define PATH_SEPARATOR "/"
#define DEFAULT_INTF "lanplus"
#define HAVE_CRYPTO_MD5 1
#define HAVE_CRYPTO_SHA256 1
#define ENABLE_FILE_SECURITY 1
#define IPMI_INTF_LAN 1
#define IPMI_INTF_LANPLUS 1
#ifdef __linux__
#define IPMI_INTF_OPEN 1
#define HAVE_OPENIPMI_H 1
#define HAVE_BYTESWAP_H 1
#endif
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define WORDS_BIGENDIAN 1
#endif
/* The external enterprise registry loader is not used. */
#define IANADIR "/dev/null"
#define IANAUSERDIR "/dev/null"
#endif
