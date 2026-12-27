/* SPDX-License-Identifier: GPL-2.0-only */
#include "tools_remote.h"
#include "convert.h"
#include "process_host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

/* One foreground OpenSSH owner per endpoint. Its private directory holds both the
 * control socket and any forwarded console sockets. No global session state. */
struct snag_tunnel {
    struct snag_tunnel *next;
    struct snag_child child;
    char *alias;
    json_t *services;
    char dir[sizeof("/tmp/snag-ssh-XXXXXX")];
    char option[sizeof("ControlPath=") + sizeof("/tmp/snag-ssh-XXXXXX") + 3u];
    json_t *active;
};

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
    if (!strcmp(call->name, "wireguard") &&
        snag_json_arg_keys(args, "endpoint role action", "yield_ms", error, size) &&
        snag_string_in(snag_json_string(args, "role"), "client server") &&
        snag_string_in(snag_json_string(args, "action"), "up down status")) return true;
    snag_errorf(error, size, "Use client or server and up, down or status");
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
    for (struct snag_tunnel *t = config->tunnels; t; t = t->next) {
        if (json_object_get(config->remotes, t->alias) != profile) continue;
        ssh->args[ssh->count++] = "-o";
        ssh->args[ssh->count++] = t->option;
        /* A disappeared master must not turn a multiplexed operation into a
         * fresh direct connection. OpenSSH only uses this on fallback. */
        ssh->args[ssh->count++] = "-oProxyCommand=/usr/bin/false";
        break;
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

#ifndef _WIN32
/* Control commands do not carry application data. Discard diagnostics from SSH
 * and WireGuard, which can contain server-controlled text or profile secrets. */
static int
wait_child(struct snag_child *child, const char *ready, snag_tool_pump_fn pump, void *owner)
{
    uint64_t start = snag_monotonic_ms();
    for (;;) {
        char discard[4096];
        for (unsigned int i = 0; i < 2; ++i)
            (void)snag_child_read(child, i, discard, sizeof(discard));
        int rc = snag_child_exited(child);
        if (rc) return !ready && rc > 0 && !snag_child_reap(child) && !child->exit_code ? 0 : -1;
        if (ready && !access(ready, F_OK)) return 0;
        if (snag_monotonic_ms() - start > 30000u) return -1;
        if (pump(owner, 20u)) return -1;
    }
}

static int
run(struct snag_config *config, const char **argv, struct snag_child *master,
    const char *ready, snag_tool_pump_fn pump, void *owner, char *error, size_t size)
{
    struct snag_child one;
    struct snag_child *child = master ? master : &one;
    snag_child_init(child);
    char **env = snag_tools_environment(config);
    if (!env) return -1;
    int rc = spawn(child, argv, env, error, size);
    snag_environment_entries_free(env);
    if (!rc) {
        snag_child_close_stream(child, 2u);
        rc = wait_child(child, ready, pump, owner);
    }
    if (!master) snag_child_free(child);
    return rc;
}

static const char *
control_path(const struct snag_tunnel *t)
{
    return t->option + sizeof("ControlPath=") - 1u;
}

static void
release(struct snag_tunnel *t)
{
    snag_child_free(&t->child);
    if (t->option[0]) {
        unlink(control_path(t));
        for (void *it = json_object_iter(t->active); it;
            it = json_object_iter_next(t->active, it)) {
            const char *path = json_string_value(json_object_iter_value(it));
            if (path && *path == '/') unlink(path);
        }
        rmdir(t->dir);
    }
    free(t->alias);
    json_decref(t->active);
    json_decref(t->services);
    free(t);
}

static void
remove_tunnel(struct snag_tunnel **slot)
{
    struct snag_tunnel *t = *slot;
    *slot = t->next;
    release(t);
}

static int
open_tunnel(struct snag_config *config, const char *alias, snag_tool_pump_fn pump, void *owner,
    char *error, size_t size)
{
    const json_t *profile = json_object_get(config->remotes, alias);
    struct snag_ssh ssh = {0};
    struct snag_tunnel *t = calloc(1u, sizeof(*t));
    if (!t) return -1;
    snag_child_init(&t->child);
    t->alias = strdup(alias);
    t->active = json_object();
    t->services = json_incref(json_object_get(profile, "services"));
    int rc = -1;
    if (!t->alias || !t->active ||
        snag_ssh_options(&ssh, config, profile, false, error, size) < 0) goto out;
    memcpy(t->dir, "/tmp/snag-ssh-XXXXXX", sizeof(t->dir));
    if (!mkdtemp(t->dir)) goto out;
    snprintf(t->option, sizeof(t->option), "ControlPath=%s/m", t->dir);
    size_t n = ssh.count;
    ssh.args[n++] = "-qMNT";
    ssh.args[n++] = "-o";
    ssh.args[n++] = t->option;
    ssh.args[n++] = "--";
    ssh.args[n++] = snag_json_string(profile, "host");
    ssh.args[n] = NULL;
    rc = run(config, ssh.args, &t->child, control_path(t), pump, owner, error, size);
    if (rc < 0) {
        if (!*error) snag_errorf(error, size, "SSH did not open; check the host, pin and key");
        goto out;
    }
    t->next = config->tunnels;
    config->tunnels = t;
out:
    if (rc) release(t);
    snag_ssh_free(&ssh);
    return rc;
}

/* The caller selects names, never a forwarding destination or a bind address. */
static int
route(struct snag_config *config, struct snag_tunnel *t, const char *name, bool add,
    snag_tool_pump_fn pump, void *owner, char *error, size_t size)
{
    const json_t *profile = json_object_get(config->remotes, t->alias);
    const json_t *service = json_object_get(t->services, name);
    if (!service) return snag_errorf(error, size, "Unknown service for this endpoint");
    if (add == (json_object_get(t->active, name) != NULL)) return 0;
    bool reverse = json_is_true(json_object_get(service, "reverse"));
    const char *socket = snag_json_string(service, "socket");
    char address[96];
    struct snag_buf spec = {.max = SNAG_PATH_MAX_BYTES + sizeof(address) + 1u};
    int rc = -1;
    bool stream = !json_object_get(service, "local");
    if (stream) {
        /* Use a short local path even when the configured alias is long. */
        size_t index = 0u;
        json_t *services = t->services;
        for (void *it = json_object_iter(services); it; it = json_object_iter_next(services, it)) {
            if (!strcmp(json_object_iter_key(it), name)) break;
            ++index;
        }
        snprintf(address, sizeof(address), "%s/s%zu", t->dir, index);
        if (socket) {
            if (snag_buf_printf(&spec, "%s:%s", address, socket) < 0) goto out;
        } else {
            int port = (int)json_integer_value(json_object_get(service, "remote"));
            if (snag_buf_printf(&spec, "%s:127.0.0.1:%d", address, port) < 0) goto out;
        }
    } else {
        int local = (int)json_integer_value(json_object_get(service, "local"));
        int remote = (int)json_integer_value(json_object_get(service, "remote"));
        snprintf(address, sizeof(address), "127.0.0.1:%d", reverse ? remote : local);
        if (snag_buf_printf(&spec, "%s:127.0.0.1:%d", address, reverse ? local : remote) < 0)
            goto out;
    }
    if (snag_buf_terminate(&spec) < 0) goto out;
    const char *argv[] = {"ssh", "-F", "/dev/null", "-S", control_path(t), "-O",
        add ? "forward" : "cancel", reverse ? "-R" : "-L", (char *)spec.data,
        "--", snag_json_string(profile, "host"), NULL};
    if (add && json_object_set_new(t->active, name, json_string(address)) < 0) goto out;
    rc = run(config, argv, NULL, NULL, pump, owner, error, size);
    if (rc) {
        if (add) json_object_del(t->active, name);
        if (!*error) snag_errorf(error, size, "SSH route failed; check listener and permissions");
    } else if (!add) {
        json_object_del(t->active, name);
        if (stream) unlink(address);
    }
out:
    snag_buf_free(&spec);
    return rc;
}

static struct snag_tunnel **
find_tunnel(struct snag_config *config, const char *alias)
{
    struct snag_tunnel **slot = &config->tunnels;
    while (*slot && strcmp((*slot)->alias, alias)) slot = &(*slot)->next;
    return slot;
}

/* A selected provider or MCP URL may only use its owner's private listener.
 * Resolving the route before starting any child also rejects a bare endpoint,
 * reverse route or WireGuard role masquerading as an HTTP service. */
static const char *
http_socket(struct snag_config *config, const char *entry, bool validate)
{
    const char *name = strchr(entry, '/');
    if (!name || name == entry) return NULL;
    size_t length = (size_t)(name - entry);
    char *alias = malloc(length + 1u);
    if (!alias) return NULL;
    memcpy(alias, entry, length);
    alias[length] = '\0';
    const json_t *profile = json_object_get(config->remotes, alias);
    const json_t *service = json_object_get(json_object_get(profile, "services"), ++name);
    struct snag_tunnel *t = *find_tunnel(config, alias);
    free(alias);
    if (!service || json_object_get(service, "local")) return NULL;
    if (validate) return entry;
    return t ? snag_json_string(t->active, name) : NULL;
}

int
snag_remote_bind(struct snag_config *config, bool validate, char *error, size_t size)
{
    for (size_t i = 0; i < config->provider_count; ++i) {
        struct snag_provider_config *p = &config->providers[i];
        if (!p->route[0]) continue;
        const char *path = http_socket(config, p->route, validate);
        if (!path || (!validate && !snag_strcpy(p->route_socket, sizeof(p->route_socket), path)))
            goto invalid;
    }
    for (void *it = json_object_iter(config->mcp_servers); it;
        it = json_object_iter_next(config->mcp_servers, it)) {
        json_t *server = json_object_iter_value(it);
        const char *entry = snag_json_string(server, "route");
        if (!entry || json_is_false(json_object_get(server, "enabled"))) continue;
        const char *path = http_socket(config, entry, validate);
        if (!path || (!validate && json_object_set_new(server, "route_socket", json_string(path))))
            goto invalid;
    }
    return 0;
invalid:
    return snag_errorf(error, size, "HTTP route requires a private endpoint/service listener");
}

static bool
required(const struct snag_config *config, const char *alias, const char *name)
{
    size_t n = strlen(alias);
    for (size_t i = 0; i < json_array_size(config->connect); ++i) {
        const char *s = json_string_value(json_array_get(config->connect, i));
        if (!strncmp(alias, s, n) && (!s[n] || s[n] == '/') &&
            (!name || (s[n] && !strcmp(s + n + 1u, name)))) return true;
    }
    return false;
}

int
snag_remote_route(struct snag_config *config, const struct snag_response_item *call,
    snag_tool_pump_fn pump, void *owner, json_t **result)
{
    const json_t *args = call->arguments;
    bool service = !strcmp(call->name, "route");
    const char *alias = snag_json_string(args, "endpoint");
    const char *action = snag_json_string(args, "action");
    const char *name = snag_json_string(args, "service");
    char error[256] = {0};
    char *text = NULL;
    if (!snag_json_arg_keys(args, service ? "endpoint action service" : "endpoint action",
            "", error, sizeof(error)) || !alias || !action ||
        !snag_json_string(json_object_get(config->remotes, alias), "user") ||
        (service && !name) || !snag_string_in(action, service ? "add remove" : "open close status"))
        goto out;
    if (snag_string_in(action, "remove close") && required(config, alias, name)) {
        snag_errorf(error, sizeof(error), "The startup configuration requires this connection");
        goto out;
    }
    struct snag_tunnel **slot = find_tunnel(config, alias);
    if (!strcmp(action, "close")) {
        if (*slot) remove_tunnel(slot);
    } else if (!strcmp(action, "open")) {
        if (*slot && snag_child_exited(&(*slot)->child)) remove_tunnel(slot);
        if (!*slot && open_tunnel(config, alias, pump, owner, error, sizeof(error)) < 0) goto out;
        slot = find_tunnel(config, alias);
    } else if (service) {
        if (!*slot || snag_child_exited(&(*slot)->child)) {
            snag_errorf(error, sizeof(error), "Open this endpoint with ssh_tunnel first");
            goto out;
        }
        if (route(config, *slot, name, !strcmp(action, "add"), pump, owner,
                error, sizeof(error)) < 0) goto out;
    }
    bool up = *slot && !strcmp((*slot)->alias, alias) && !snag_child_exited(&(*slot)->child);
    json_t *status = json_pack("{s:s,s:b,s:o}", "endpoint", alias, "open", (int)up,
        "listeners", up ? json_incref((*slot)->active) : json_object());
    if (status) text = json_dumps(status, JSON_COMPACT | JSON_ENSURE_ASCII);
    json_decref(status);
out:
    *result = snag_tool_result_terminal(text != NULL,
        text ? text : *error ? error : "Invalid endpoint, service or action");
    free(text);
    return *result ? 0 : -1;
}

/* Validate all startup names before the first change. Replaying a failed set
 * keeps already established interfaces, masters and listeners. */
static int
connect_one(struct snag_config *config, const char *entry, bool validate, snag_tool_pump_fn pump,
    void *owner, char *error, size_t size)
{
    bool wg = !strncmp(entry, "wireguard:", 10u);
    char *alias = strdup(entry + (wg ? 10 : 0));
    if (!alias) return -1;
    char *name = strchr(alias, '/');
    if (name) *name++ = '\0';
    const json_t *profile = json_object_get(config->remotes, alias);
    int rc = -1;
    if (wg) {
        const char *device = !name ? NULL : !strcmp(name, "client") ?
            snag_json_string(profile, "wg_client") : !strcmp(name, "server") ?
            snag_json_string(profile, "wg_server") : NULL;
        if (!device) goto invalid;
        if (validate) {
            rc = 0;
            goto out;
        }
        struct snag_child child;
        snag_child_init(&child);
        char **env = snag_tools_environment(config);
        json_t *args = json_pack("{s:s,s:s}", "role", name, "action", "status");
        if (args && env && wireguard(&child, profile, args, env, error, size) == 0) {
            snag_child_close_stream(&child, 2u);
            rc = wait_child(&child, NULL, pump, owner);
        }
        json_decref(args);
        snag_environment_entries_free(env);
        snag_child_free(&child);
        if (rc && !pump(owner, 0u)) {
            const char *argv[] = {"wg-quick", "up", device, NULL};
            rc = run(config, argv, NULL, NULL, pump, owner, error, size);
        }
    } else {
        if (!snag_json_string(profile, "user") || (name &&
                !json_object_get(json_object_get(profile, "services"), name))) goto invalid;
        if (validate) {
            struct snag_ssh ssh = {0};
            rc = snag_ssh_options(&ssh, config, profile, false, error, size);
            snag_ssh_free(&ssh);
            goto out;
        }
        struct snag_tunnel **slot = find_tunnel(config, alias);
        if (*slot && snag_child_exited(&(*slot)->child)) remove_tunnel(slot);
        if (!*slot && open_tunnel(config, alias, pump, owner, error, size) < 0) goto out;
        rc = name ? route(config, *find_tunnel(config, alias), name, true, pump, owner,
            error, size) : 0;
    }
    goto out;
invalid:
    snag_errorf(error, size, "Unknown startup endpoint, service or WireGuard role: %.120s", entry);
out:
    free(alias);
    return rc;
}

int
snag_remote_connect(struct snag_config *config, snag_tool_pump_fn pump,
    int (*notice)(void *, const char *), void *owner, char *error, size_t size)
{
    if (snag_remote_bind(config, true, error, size) < 0) return -1;
    size_t n = json_array_size(config->connect);
    for (size_t i = 0; i < n; ++i) {
        const char *entry = json_string_value(json_array_get(config->connect, i));
        if (connect_one(config, entry, true, pump, owner, error, size) < 0) return -1;
    }
    unsigned int delay = 250u;
    size_t i = 0u;
    while (i < n) {
        if (pump(owner, 0u)) return 1;
        *error = '\0';
        const char *entry = json_string_value(json_array_get(config->connect, i));
        if (!connect_one(config, entry, false, pump, owner, error, size)) {
            ++i;
            continue;
        }
        if (pump(owner, 0u)) return 1;
        char message[384];
        snprintf(message, sizeof(message), "%.96s: %.190s. Retrying in %u ms; Ctrl-C cancels.",
            entry, *error ? error : "Cannot connect", delay);
        if (notice(owner, message) < 0) return -1;
        for (unsigned int waited = 0; waited < delay; waited += 50u)
            if (pump(owner, 50u)) return 1;
        if (delay < 8000u) delay *= 2u;
        i = 0u;
    }
    return snag_remote_bind(config, false, error, size);
}

void
snag_remote_close(struct snag_config *config)
{
    while (config->tunnels) remove_tunnel(&config->tunnels);
}
#endif
