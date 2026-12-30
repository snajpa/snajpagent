/* SPDX-License-Identifier: GPL-2.0-only */
/* Included in libbb/executable.c. On systems without /proc/self/exe, retain
 * the absolute executable path across re-exec even with an empty PATH. A
 * vfork child cannot allocate, change the environment or rewrite caller argv. */
int
snag_applet_exec(char *const argv[], char *const envp[])
{
    size_t n = 0;
    while (argv[n]) ++n;
    char *args[n + 3];
    args[0] = (char *)bb_busybox_exec_path;
    args[1] = (char *)"busybox";
    memcpy(args + 2, argv, (n + 1) * sizeof(*argv));
    return execve(args[0], args, envp);
}
