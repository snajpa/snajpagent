/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_TOOLS_REMOTE_H
#define SNAJPAGENT_TOOLS_REMOTE_H

#include "tools.h"

struct snag_child;
char **snag_tools_environment(const struct snag_config *);
int snag_remote_connect(struct snag_config *, snag_tool_pump_fn, int (*)(void *, const char *),
    void *, char *, size_t);
const char *snag_remote_device(const json_t *, const char *);
bool snag_remote_device_required(const struct snag_config *, const char *);
bool snag_remote_required(const struct snag_config *, const char *, const char *);
bool snag_remote_fixed(const struct snag_config *, const char *);
bool snag_remote_open(struct snag_config *, const char *);
int snag_remote_restore(struct snag_config *, json_t *);
void snag_remote_prune(struct snag_config *, const struct snag_config *);
int snag_remote_bind(struct snag_config *, bool, char *, size_t);
void snag_remote_close(struct snag_config *);
int snag_remote_route(struct snag_config *, const struct snag_response_item *, snag_tool_pump_fn,
    void *, json_t **);
bool snag_remote_arguments(const struct snag_response_item *, char *, size_t);
int snag_remote_start(struct snag_child *, const struct snag_response_item *,
    const struct snag_config *, char **, char *, size_t);

const char *snag_remote_program(const char *);
int snag_ipmi_main(int, char **, bool);
int snag_ssh_main(int, char **);
int snag_wireguard_main(int, char **);
int snag_ssh_desktop(struct snag_child *, const struct snag_config *, const json_t *, int,
    char **, char *, size_t);
int snag_vnc(const struct snag_response_item *, const struct snag_config *, struct snag_session *,
    snag_tool_pump_fn, void *, snag_wake_fd, json_t **);
#endif
