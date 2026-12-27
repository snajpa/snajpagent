/* SPDX-License-Identifier: GPL-2.0-only */
#include "tools_remote.h"
#include "convert.h"
#include "process_host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool
snag_remote_arguments(const struct snag_response_item *call, char *error, size_t size)
{
    const json_t *args = call->arguments;
    const char *endpoint;
    if (!snag_json_arg_text(args, "endpoint", 1u, SNAG_CONFIG_FILE_MAX, false, &endpoint,
            error, size)) return false;
    if (!strcmp(call->name, "ssh_exec")) {
        const char *command;
        return snag_json_arg_keys(args, "endpoint command", "yield_ms", error, size) &&
            snag_json_arg_text(args, "command", 1u, SNAG_TOOL_COMMAND_MAX, false, &command,
                error, size);
    }
    if (!strcmp(call->name, "scp")) {
        const char *local;
        const char *remote;
        if (!snag_json_arg_keys(args, "endpoint direction local remote", "yield_ms", error, size) ||
            !snag_json_arg_text(args, "local", 1u, SNAG_PATH_MAX_BYTES, false, &local, error,
                size) ||
            !snag_json_arg_text(args, "remote", 1u, SNAG_PATH_MAX_BYTES, false, &remote, error,
                size)) return false;
        if (snag_string_in(snag_json_string(args, "direction"), "upload download") &&
            *local == '/' && *remote == '/' && !strpbrk(remote, "*?[]{}\\\r\n")) return true;
        snag_errorf(error, size, "Use upload or download with absolute paths and no remote globs");
        return false;
    }
    bool wg = !strcmp(call->name, "wireguard");
    if (snag_json_arg_keys(args, wg ? "endpoint role action" : "endpoint role",
            wg ? "yield_ms" : "",
            error, size) && snag_string_in(snag_json_string(args, "role"), "client server") &&
        (!wg || snag_string_in(snag_json_string(args, "action"), "up down status"))) return true;
    snag_errorf(error, size, "Use client or server; WireGuard requires up, down or status");
    return false;
}

void
snag_ssh_free(struct snag_ssh *ssh)
{
    snag_buf_free(&ssh->known);
    snag_buf_free(&ssh->user);
}

int
snag_ssh_options(struct snag_ssh *ssh, const struct snag_config *config, const json_t *profile,
    bool copy, char *error, size_t size)
{
    const char *identity = snag_json_string(profile, "identity");
    const char *user = snag_json_string(profile, "user");
    int port = (int)json_integer_value(json_object_get(profile, "port"));
    if (!user || !config->remote_root) return snag_errorf(error, size, "SSH is not configured");
    /* OpenSSH expands tokens and parses multiple paths inside this one option. */
    if (strpbrk(config->remote_root, "\"\\%$\r\n") || (identity && strpbrk(identity, "%$")))
        return snag_errorf(error, size, "Unsupported OpenSSH path expansion in configured path");
    snag_buf_init(&ssh->known, SNAG_PATH_MAX_BYTES + 128u);
    snag_buf_init(&ssh->user, SNAG_PATH_MAX_BYTES + 8u);
    if (snag_buf_printf(&ssh->known, "UserKnownHostsFile=\"%s/known_hosts\" "
            "~/.ssh/known_hosts ~/.ssh/known_hosts2", config->remote_root) < 0 ||
        snag_buf_terminate(&ssh->known) < 0 || snag_buf_printf(&ssh->user, "User=%s", user) < 0 ||
        snag_buf_terminate(&ssh->user) < 0) return -1;
    snprintf(ssh->port, sizeof(ssh->port), "Port=%d", port ? port : 22);
    const char *options[] = {copy ? "scp" : "ssh", "-F", "/dev/null", "-oBatchMode=yes",
        "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no",
        "-oPreferredAuthentications=publickey",
        "-oConnectTimeout=10", "-oServerAliveInterval=20", "-oExitOnForwardFailure=yes",
        "-o", (char *)ssh->known.data, "-o", (char *)ssh->user.data, "-o", ssh->port};
    memcpy(ssh->args, options, sizeof(options));
    ssh->count = sizeof(options) / sizeof(*options);
    if (identity) {
        ssh->args[ssh->count++] = "-oIdentitiesOnly=yes";
        ssh->args[ssh->count++] = "-i";
        ssh->args[ssh->count++] = identity;
    }
    return 0;
}

static int
spawn(struct snag_child *child, const char **argv, char **env, char *error, size_t size)
{
    const char *name = argv[0];
    char *program = snag_find_program(name);
    if (!program) return snag_errorf(error, size, "%s not found in absolute PATH entries", name);
    argv[0] = program;
    int rc = snag_child_spawn_host_env(child, argv, env);
    if (rc < 0) snag_errorf(error, size, "Cannot start %s: %s", name, strerror(errno));
    free(program);
    return rc;
}

static int
wireguard(struct snag_child *child, const json_t *profile, const json_t *args, char **env,
    char *error, size_t size)
{
    bool server = !strcmp(snag_json_string(args, "role"), "server");
    const char *name = snag_json_string(profile, server ? "wg_server" : "wg_client");
    const char *action = snag_json_string(args, "action");
    if (!name) return snag_errorf(error, size, "WireGuard role is not configured here");
    if (strcmp(action, "status")) {
        const char *argv[] = {"wg-quick", action, name, NULL};
        return spawn(child, argv, env, error, size);
    }
#ifdef __APPLE__
    /* Darwin wg-quick assigns a fresh utun device to the profile on each up. */
    char path[64];
    char device[32];
    snprintf(path, sizeof(path), "/var/run/wireguard/%s.name", name);
    FILE *file = fopen(path, "r");
    if (file) {
        bool ok = fgets(device, sizeof(device), file) != NULL;
        fclose(file);
        if (!ok) return snag_errorf(error, size, "Cannot read WireGuard interface name");
        device[strcspn(device, "\r\n")] = '\0';
        if (strncmp(device, "utun", 4u) || !device[4] ||
            device[4 + strspn(device + 4, "0123456789")])
            return snag_errorf(error, size, "Invalid WireGuard interface name");
        name = device;
    }
#endif /* __APPLE__ */
    const char *argv[] = {"wg", "show", name, "latest-handshakes", NULL};
    return spawn(child, argv, env, error, size);
}

int
snag_remote_start(struct snag_child *child, const struct snag_response_item *call,
    const struct snag_config *config, char **env, char *error, size_t size)
{
    const json_t *args = call->arguments;
    const json_t *profile = json_object_get(config->remotes, snag_json_string(args, "endpoint"));
    if (!profile) return snag_errorf(error, size, "Unknown endpoint in remotes.json");
    if (!strcmp(call->name, "wireguard"))
        return wireguard(child, profile, args, env, error, size);

    const char *host = snag_json_string(profile, "host");
    struct snag_ssh ssh = {0};
    struct snag_buf target = {.max = 2u * SNAG_PATH_MAX_BYTES + 8u};
    bool copy = !strcmp(call->name, "scp");
    int rc = -1;
    if (snag_ssh_options(&ssh, config, profile, copy, error, size) < 0) goto out;
    size_t n = ssh.count;
    if (copy) {
        const char *local = snag_json_string(args, "local");
        const char *path = snag_json_string(args, "remote");
        bool upload = !strcmp(snag_json_string(args, "direction"), "upload");
        if (snag_buf_printf(&target, strchr(host, ':') ? "[%s]:%s" : "%s:%s", host, path) < 0 ||
            snag_buf_terminate(&target) < 0) goto out;
        ssh.args[n++] = "--";
        ssh.args[n++] = upload ? local : (char *)target.data;
        ssh.args[n++] = upload ? (char *)target.data : local;
    } else if (!strcmp(call->name, "ssh_irc")) {
        bool server = !strcmp(snag_json_string(args, "role"), "server");
        int local = (int)json_integer_value(json_object_get(profile, "irc_local"));
        int remote = (int)json_integer_value(json_object_get(profile, "irc_remote"));
        if (!local || !remote) {
            snag_errorf(error, size, "Configure both IRC loopback ports for this endpoint");
            goto out;
        }
        if (snag_buf_printf(&target, "127.0.0.1:%d:127.0.0.1:%d",
                server ? remote : local, server ? local : remote) < 0 ||
            snag_buf_terminate(&target) < 0) goto out;
        ssh.args[n++] = "-NT";
        ssh.args[n++] = server ? "-R" : "-L";
        ssh.args[n++] = (char *)target.data;
        ssh.args[n++] = host;
    } else {
        ssh.args[n++] = "-T";
        ssh.args[n++] = "--";
        ssh.args[n++] = host;
        ssh.args[n++] = snag_json_string(args, "command");
    }
    ssh.args[n] = NULL;
    rc = spawn(child, ssh.args, env, error, size);
out:
    snag_buf_free(&target);
    snag_ssh_free(&ssh);
    return rc;
}
