/* SPDX-License-Identifier: GPL-2.0-only */
/* Included in the Windows build of ipmi_sol.c only. */
#include "term_host.h"
#include <errno.h>

static struct snag_term_host console;

static void
leave_raw_mode(void)
{
    if (console.raw_input) (void)snag_term_input_restore(&console, false);
}

static void
enter_raw_mode(void)
{
    if (snag_term_input_capture(&console) < 0 || atexit(leave_raw_mode) != 0 ||
        snag_term_input_raw(&console, false) < 0) {
        fputs("SOL requires a console\n", stderr);
        exit(EXIT_FAILURE);
    }
}

static int
sol_wait(SOCKET fd, fd_set *readable)
{
    /* A short bounded wait keeps console input responsive without making
     * the library's blocking UDP socket nonblocking via WSAEventSelect. */
    for (int i = 0; i < 25; ++i) {
        struct timeval tv = {0, 0};
        FD_ZERO(readable);
        FD_SET(fd, readable);
        int rc = select(0, readable, NULL, NULL, &tv);
        if (rc) return rc;
        rc = snag_term_input_wait(&console, SNAG_WAKE_INVALID, 20);
        if (rc < 0) return -1;
        if (rc & SNAG_TERM_WAIT_INPUT) return 2;
    }
    return 0;
}
