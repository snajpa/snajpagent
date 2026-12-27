/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_TOOLS_REMOTE_H
#define SNAJPAGENT_TOOLS_REMOTE_H

#include "tools.h"

struct snag_child;
bool snag_remote_arguments(const struct snag_response_item *, char *, size_t);
int snag_remote_start(struct snag_child *, const struct snag_response_item *,
    const struct snag_config *, char **, char *, size_t);

/* The options and destination borrow from the loaded profile until spawn. */
struct snag_ssh {
    const char *args[32];
    size_t count;
    struct snag_buf known, user;
    char port[16];
};
int snag_ssh_options(struct snag_ssh *, const struct snag_config *, const json_t *, bool,
    char *, size_t);
void snag_ssh_free(struct snag_ssh *);
int snag_vnc(const struct snag_response_item *, const struct snag_config *, struct snag_session *,
    snag_tool_pump_fn, void *, snag_wake_fd, json_t **);
#endif
