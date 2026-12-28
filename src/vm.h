/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_VM_H
#define SNAJPAGENT_VM_H

int snag_vm_main(int argc, char **argv, const char *program);

/* Private app pipes belong to the embedding host. One workspace at a time. */
int snag_vm_run(int argc, char **argv, const char *program, int input_fd, int frame_fd);

#endif
