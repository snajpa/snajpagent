/* SPDX-License-Identifier: GPL-2.0-only */
/* Included in touch.c for BSD versions with only timeval interfaces. */
#ifndef UTIME_NOW
#define UTIME_NOW (-1L)
#define UTIME_OMIT (-2L)
#endif

static int
bb_touch_times(int fd, const char *path, const struct timespec times[2], int link_only)
{
    struct timeval tv[2];
    const struct timeval *values = NULL;
    if (times && (times[0].tv_nsec != UTIME_NOW || times[1].tv_nsec != UTIME_NOW)) {
        struct timeval now;
        struct stat st;
        if (times[0].tv_nsec == UTIME_OMIT || times[1].tv_nsec == UTIME_OMIT) {
            int rc = fd >= 0 ? fstat(fd, &st) : link_only ? lstat(path, &st) : stat(path, &st);
            if (rc < 0) return -1;
        }
        if (gettimeofday(&now, NULL) < 0) return -1;
        for (int i = 0; i < 2; i++) {
            struct timespec time = times[i];
            if (time.tv_nsec == UTIME_OMIT) time = i ? st.st_mtim : st.st_atim;
            if (time.tv_nsec == UTIME_NOW) tv[i] = now;
            else {
                tv[i].tv_sec = time.tv_sec;
                tv[i].tv_usec = time.tv_nsec / 1000;
            }
        }
        values = tv;
    }
    if (fd >= 0) return futimes(fd, values);
    if (link_only) {
#if defined(__OpenBSD__) && defined(SNAG_OLD_BSD)
        errno = ENOSYS;
        return -1;
#else
        return lutimes(path, values);
#endif
    }
    return utimes(path, values);
}
