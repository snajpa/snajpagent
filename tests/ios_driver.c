/* SPDX-License-Identifier: GPL-2.0-only */
#include "vm.h"
#include <signal.h>
#include <string.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[1], "vm") || strcmp(argv[2], "--internal-app")) return 2;
    signal(SIGPIPE, SIG_IGN);
    int input = dup(STDIN_FILENO), output = dup(STDOUT_FILENO);
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    return snag_vm_run(argc - 2, argv + 2, argv[0], input, output);
}
