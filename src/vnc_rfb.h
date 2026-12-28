/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_VNC_RFB_H
#define SNAJPAGENT_VNC_RFB_H

#include "base.h"

struct snag_rfb {
    void *opaque;
    int (*read)(void *, void *, size_t);
    int (*write)(void *, const void *, size_t);
    int (*checkpoint)(void *);
    const char *error;
    uint16_t width, height;
    unsigned int red, green, blue;
};

int snag_rfb_connect(struct snag_rfb *, const char *user, const char *password);
int snag_rfb_click(struct snag_rfb *, uint16_t x, uint16_t y);
int snag_rfb_key(struct snag_rfb *, const char *chord);
int snag_rfb_type(struct snag_rfb *, const char *text);
int snag_rfb_confirm(struct snag_rfb *);
int snag_rfb_screen(struct snag_rfb *, struct snag_buf *png);

#endif
