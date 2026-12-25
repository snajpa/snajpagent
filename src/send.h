/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_SEND_H
#define SNAJPAGENT_SEND_H

#if SNAJPAGENT_VM
#include "tools.h"

struct snag_view_channel;
/* Consumes the request; returns an owned response or NULL on transport loss. */
json_t *snag_view_request(struct snag_view_channel *, json_t *, const char *expected,
    snag_tool_pump_fn, void *);
int snag_send_hello(struct snag_view_channel *, const char *, const char *,
    snag_tool_pump_fn, void *, char *, size_t);
#endif

int snag_send_main(int argc, char **argv);

#endif
