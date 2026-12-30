/* SPDX-License-Identifier: GPL-2.0-only */
/* Build configuration for the selected, unmodified IPMItool library sources. */
#ifndef SNAG_IPMITOOL_CONFIG_H
#define SNAG_IPMITOOL_CONFIG_H
#define HAVE_CONFIG_H 1
#define HAVE_PRAGMA_PACK 1
#define HAVE_TERMIOS_H 1
#define HAVE_PATHS_H 1
#include <unistd.h>
/* Some system headers hide the declaration under strict POSIX flags. */
extern char *getpass(const char *);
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
