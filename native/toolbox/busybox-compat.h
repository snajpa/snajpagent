/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_BUSYBOX_COMPAT_H
#define SNAJPAGENT_BUSYBOX_COMPAT_H

/* Use the fallbacks in BusyBox's platform.c on early BSD releases. */
#undef HAVE_STRCHRNUL
#undef HAVE_MEMRCHR
#undef HAVE_MEMPCPY
#define strchrnul bb_strchrnul
#define memrchr bb_memrchr

#ifdef SNAG_OLD_BSD
#undef HAVE_DPRINTF
#undef HAVE_STPCPY
#undef HAVE_STPNCPY
#undef HAVE_TTYNAME_R
#undef HAVE_GETLINE
#undef HAVE_STRCASESTR
#define dprintf bb_dprintf
#define stpcpy bb_stpcpy
#define stpncpy bb_stpncpy
#define strcasestr bb_strcasestr
#define getline bb_getline
#define strnlen bb_strnlen
#define strndup bb_strndup

static inline size_t
bb_strnlen(const char *s, size_t n)
{
    const char *end = memchr(s, 0, n);
    return end ? (size_t)(end - s) : n;
}

static inline char *
bb_strndup(const char *s, size_t n)
{
    size_t size = bb_strnlen(s, n);
    char *dup = malloc(size + 1);
    if (dup) {
        memcpy(dup, s, size);
        dup[size] = '\0';
    }
    return dup;
}
#endif
#endif
