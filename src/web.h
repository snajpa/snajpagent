/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_WEB_H
#define SNAJPAGENT_WEB_H

#include <stdbool.h>

#define SNAG_WEB_PANES "\033]2;SNAJPAGENT-WEB:"
#define SNAG_WEB_HOST "snajpagent-web"

/* argv contains only the arguments of the selected interactive command. */
int snag_web_run(const char *program, bool vim, int argc, char **argv, const char *option);

#endif
