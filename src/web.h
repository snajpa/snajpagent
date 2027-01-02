/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_WEB_H
#define SNAJPAGENT_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SNAG_WEB_HOST "snajpagent-web"

struct snag_cli;
struct snag_config;
struct snag_web;
struct snag_web_endpoint;
#ifndef _WIN32
struct snag_vm_grid;
struct snag_buf;
struct pollfd;
struct snag_web *snag_web_open(
    struct snag_web_endpoint *, int directory, const struct snag_config *);
int snag_web_save(const struct snag_web *, int directory);
void snag_web_close(struct snag_web *);
const char *snag_web_audio(const struct snag_web *);
const char *snag_web_link(const struct snag_web *);
bool snag_web_connected(const struct snag_web *);
int snag_web_font(struct snag_web *, unsigned int);
int snag_web_wait(struct snag_web *, int *signal_number);
void snag_web_size(const struct snag_web *, size_t *, size_t *);
/* Share the workspace poll, decoder and composed frame. HTTP never calls
 * back into the workspace while it owns a request or client slot. */
void snag_grid_pty_output(uint64_t *at, uint64_t *by);
void snag_web_pty_output(struct snag_web *);
bool snag_web_settling(const struct snag_web *);
bool snag_web_defer(struct snag_web *);
size_t snag_web_poll(struct snag_web *, struct pollfd *, int *);
int snag_web_step(struct snag_web *, const struct pollfd *, struct snag_buf *);
int snag_grid_frame(struct snag_buf *, struct snag_vm_grid *, const struct snag_buf *,
    size_t, size_t, bool, bool, bool, size_t *);
int snag_web_frame(struct snag_web *, struct snag_vm_grid *, const struct snag_buf *,
    size_t, size_t, bool, bool);
#endif

/* argv contains only the arguments of the selected interactive command. */
int snag_web_run(const char *program, int argc, char **argv, const struct snag_cli *cli);

#endif
