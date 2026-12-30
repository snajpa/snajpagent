/* SPDX-License-Identifier: GPL-2.0-only */
#include "app.h"
#include "base.h"
#include "cli.h"
#include "login.h"
#include "mcp.h"
#include "office.h"
#include "render.h"
#include "remote.h"
#include "send.h"
#include "session_host.h"
#include "snajpagent.h"
#include "skills.h"
#include "store_convert.h"
#include "store_optimize.h"
#include "tools_remote.h"
#include "top.h"
#include "vm.h"
#include "ui.h"
#include "web.h"
#ifdef _WIN32
#include "process_host.h"
#endif

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if SNAJPAGENT_TOOLBOX
int snag_busybox(int, char **);
int snag_is_applet(const char *);

/* BusyBox may change argv, process-wide state and signal dispositions.
 * Enter it only at process startup, before initializing the agent. */
static void
toolbox(int argc, char **argv)
{
#if defined(__linux__) || defined(_WIN32)
    /* The standalone shell re-execs the image with a bare applet name. */
    const char *name = argv[0];
#ifdef _WIN32
    if (!strncmp(name, "1:/", 3) || !strncmp(name, "2:/", 3)) name += 3;
#endif
    if (snag_is_applet(name)) exit(snag_busybox(argc, argv));
#endif
    if (argc < 2 || (strcmp(argv[1], "busybox") && strcmp(argv[1], "rg"))) return;
    if (!strcmp(argv[1], "rg") && !snag_is_applet("rg")) {
        (void)fprintf(stderr, "rg: not bundled for this target\n");
        exit(127);
    }
#if !defined(__linux__) && !defined(_WIN32)
    /* No /proc/self/exe. Keep the resolved image name across cd and exec. */
    extern const char *bb_busybox_exec_path;
    bb_busybox_exec_path = snag_toolbox;
    if (!bb_busybox_exec_path) {
        (void)fprintf(stderr, "busybox: cannot locate executable\n");
        exit(126);
    }
#endif
    exit(snag_busybox(argc - 1, argv + 1));
}
#endif

static int
run(int argc, char **argv)
{
    struct snag_cli cli;
    char error[256] = "usage error";
    int rc;

#if SNAJPAGENT_TOOLBOX
#if defined(__linux__)
    /* Keep using this image after cd, a PATH change or an atomic update. */
    snag_toolbox = "/proc/self/exe";
#elif defined(__APPLE__)
    char path[SNAG_PATH_MAX_BYTES + 1u];
    uint32_t size = sizeof(path);
    snag_toolbox = snag_remote_program(_NSGetExecutablePath(path, &size) ? argv[0] : path);
#else
    snag_toolbox = snag_remote_program(argv[0]);
#endif
    if (argc > 0) toolbox(argc, argv);
#endif
    snag_ignore_sigpipe();
#if SNAJPAGENT_SSH
    if (argc > 1 && !strcmp(argv[1], "--internal-ssh"))
        return snag_ssh_main(argc - 2, argv + 2);
#endif
#if SNAJPAGENT_WIREGUARD
    if (argc > 1 && !strcmp(argv[1], "--internal-wireguard"))
        return snag_wireguard_main(argc - 2, argv + 2);
#endif
    if (argc > 1 && (!strcmp(argv[1], "ipmi") || !strcmp(argv[1], "--internal-ipmi"))) {
#if SNAJPAGENT_IPMI
        return snag_ipmi_main(argc - 2, argv + 2, argv[1][0] == '-');
#else
        fputs("snajpagent: IPMI unavailable in this build\n", stderr);
        return 1;
#endif
    }
#if !SNAJPAGENT_TOOLBOX || defined(__linux__)
    (void)snag_remote_program(argv[0]);
#endif
    if (argc > 1 && !strcmp(argv[1], "--internal-providers"))
        return snag_app_providers(argc - 2, argv + 2);
    if (argc == 3 && !strcmp(argv[1], "--internal-ui-frontend"))
        return snag_ui_frontend_main(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "skills")) return snag_skills_main(argc - 2, argv + 2);
    if (argc > 1 && !strcmp(argv[1], "remote"))
        return snag_remote_main(argc - 2, argv + 2, argv[0]);
    if (argc > 1 && !strcmp(argv[1], "vm")) return snag_vm_main(argc - 2, argv + 2, argv[0]);
    if (argc > 1 && !strcmp(argv[1], "convert")) {
        return snag_convert_main(argc - 2, argv + 2);
    }
    if (argc > 1 && !strcmp(argv[1], "optimize"))
        return snag_optimize_main(argc - 2, argv + 2);
    if (argc > 1 && !strcmp(argv[1], "top")) return snag_top_main(argc - 2, argv + 2);
    if (argc > 1 && !strcmp(argv[1], "send")) return snag_send_main(argc - 2, argv + 2);
    snag_office_program(argv[0]);
    if (argc > 1 && !strcmp(argv[1], "--internal-session-owner"))
        return snag_app_owner_main(argc, argv);
    (void)snag_office_worker(argc,argv);
    int report = -1;
    const char *selected = NULL;
#if SNAJPAGENT_VM && !defined(_WIN32)
    if (argc >= 4 && !strcmp(argv[1], "--internal-web-frontend")) {
        report = snag_session_inherited_channel(argv[2]);
        if (report < 0) return 2;
        selected = argv[3];
        argv[3] = argv[0];
        argc -= 3;
        argv += 3;
    }
#endif
    snag_cli_init(&cli);
    if (snag_cli_parse(&cli, argc, argv, error, sizeof(error)) < 0) {
        struct snag_render render;
        snag_render_init(&render, 0u);
        snag_render_set_color(&render, snag_cli_color(&cli, SNAG_COLOR_AUTO));
        (void)snag_render_error_ctx(&render, error);
        snag_cli_usage(STDERR_FILENO);
        snag_cli_free(&cli);
        return 2;
    }
    if (cli.help) {
        snag_cli_help(cli.manual);
        snag_cli_free(&cli);
        return 0;
    }
    if (cli.version) {
        (void)printf("%s\n", SNAJPAGENT_IDENTITY);
        snag_cli_free(&cli);
        return 0;
    }
    snag_cli_select(&cli, selected);
    if (cli.web || (report < 0 && !cli.execute && !cli.list && !cli.update_model_cache &&
            (cli.no_web || cli.resume))) {
        rc = snag_web_run(argv[0], argc - 1, argv + 1, &cli);
    } else {
        bool handled = false;
        rc = cli.mcp ? snag_mcp_cli(&cli) : snag_login_dispatch(&cli, &handled);
        if (cli.mcp) handled = true;
        if (!handled) rc = snag_app_run(&cli, argv[0], report);
    }
    snag_cli_free(&cli);
    return rc;
}

#ifdef _WIN32
/* Use native wide CRT startup (-municode); never apply the ANSI codepage. */
int
wmain(int argc, wchar_t **wide)
{
    int internal = snag_output_broker_main(argc, wide);
    if (internal >= 0) return internal;
    char **argv = snag_wide_arguments(argc, wide);
    if (!argv) {
        (void)fprintf(stderr, "snajpagent: command-line arguments are not valid Unicode\n");
        return 2;
    }
    int rc = run(argc, argv);
    snag_arguments_free(argv);
    return rc;
}
#else
int
main(int argc, char **argv)
{
    return run(argc, argv);
}
#endif
