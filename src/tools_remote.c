/* SPDX-License-Identifier: GPL-2.0-only */
#include "tools_remote.h"
#include "process_host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

static char executable[SNAG_PATH_MAX_BYTES + 1u];

const char *
snag_remote_program(const char *name)
{
    char *program = snag_program_path(name);
    if (program && snag_path_root_len(program))
        (void)snag_strcpy(executable, sizeof(executable), program);
    free(program);
    return *executable ? executable : NULL;
}

/* One foreground SSH owner per endpoint. Its private directory holds both the
 * control socket and any forwarded console sockets. No global session state. */
struct snag_tunnel {
    struct snag_tunnel *next;
    struct snag_child child;
    char *alias;
    json_t *services;
    char dir[sizeof("/tmp/snag-ssh-XXXXXX")];
    char control[sizeof("/tmp/snag-ssh-XXXXXX/m")];
    json_t *active;
};

bool
snag_remote_arguments(const struct snag_response_item *call, char *error, size_t size)
{
    const json_t *args = call->arguments;
    const char *endpoint;
    if (!snag_json_arg_text(args, "endpoint", 1u, SNAG_CONFIG_FILE_MAX, false, &endpoint,
            error, size)) return false;
    if (!strcmp(call->name, "ipmi")) {
        const json_t *words = json_object_get(args, "command");
        if (!snag_json_arg_keys(args, "endpoint command", "yield_ms", error, size)) return false;
        if (json_array_size(words) < 2u) {
            snag_errorf(error, size, "IPMI command needs a group and operation");
            return false;
        }
        for (size_t i = 0u; i < json_array_size(words); ++i) {
            const char *word = snag_json_bounded_string(json_array_get(words, i),
                SNAG_TOOL_COMMAND_MAX);
            if (!word || strpbrk(word, "\r\n")) {
                snag_errorf(error, size, "Expected nonempty IPMI arguments");
                return false;
            }
        }
        return true;
    }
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
            snag_path_root_len(local) && *remote == '/' &&
            !strpbrk(remote, "*?[]{}\\\r\n")) return true;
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

/* The endpoint and private socket come from session state, never tool arguments. */
static int
ssh_start(struct snag_child *child, const struct snag_config *config, const json_t *profile,
    const char *action, const char *first, const char *second, char **env, char *error, size_t size)
{
    const char *identity = snag_json_string(profile, "identity");
    const char *user = snag_json_string(profile, "user");
    const char *host = snag_json_string(profile, "host");
    if (!snag_remote_allowed(config, "ssh")) return snag_errorf(error, size, "SSH disabled");
    if (!user || !host || !config->remote_root) return snag_errorf(error, size,
        "SSH is not configured");
    if (!SNAJPAGENT_SSH || !*executable)
        return snag_errorf(error, size, "Native SSH is unavailable in this build");
    char port[16];
    int n = (int)json_integer_value(json_object_get(profile, "port"));
    snprintf(port, sizeof(port), "%d", n ? n : 22);
    const char *control = "";
    for (struct snag_tunnel *t = config->tunnels; t; t = t->next) {
        if (json_object_get(config->remotes, t->alias) == profile) control = t->control;
    }
    const char *argv[] = {executable, "--internal-ssh", config->remote_root, host, user,
        port, identity ? identity : "", control, action, first, second ? second : "", NULL};
    if (snag_child_spawn_host_env(child, argv, env) < 0)
        return snag_errorf(error, size, "Cannot start native SSH: %s", strerror(errno));
    return 0;
}

int
snag_ssh_desktop(struct snag_child *child, const struct snag_config *config,
    const json_t *profile, int port, char **env, char *error, size_t size)
{
    char target[16];
    snprintf(target, sizeof(target), "%d", port);
    return ssh_start(child, config, profile, "desktop", target, NULL, env, error, size);
}

const char *
snag_remote_device(const json_t *profiles, const char *entry)
{
    if (strncmp(entry, "wireguard:", 10u)) return NULL;
    const char *key = entry + 10u;
    const char *slash = strchr(key, '/');
    if (!slash || !snag_string_in(slash + 1u, "client server")) return NULL;
    const json_t *p = json_object_getn(profiles, key, (size_t)(slash - key));
    return snag_json_string(p, !strcmp(slash + 1u, "server") ? "wg_server" : "wg_client");
}

/* An alias or a second profile can name the very same device. */
bool
snag_remote_device_required(const struct snag_config *config, const char *name)
{
    for (size_t i = 0; i < json_array_size(config->connect); ++i) {
        const char *entry = json_string_value(json_array_get(config->connect, i));
        const char *device = snag_remote_device(config->inventory, entry);
        if (device && !strcmp(device, name)) return true;
    }
    return false;
}

static int
wireguard(struct snag_child *child, const struct snag_config *config, const json_t *profile,
    const char *role, const char *action, char **env, char *error, size_t size)
{
    const char *name = snag_json_string(profile,
        !strcmp(role, "server") ? "wg_server" : "wg_client");
    if (!name || !config->remote_root)
        return snag_errorf(error, size, "WireGuard role is not configured here");
    if (!SNAJPAGENT_WIREGUARD || !*executable)
        return snag_errorf(error, size, "Native WireGuard is unavailable in this build");
    if (!strcmp(action, "down") && snag_remote_device_required(config, name))
        return snag_errorf(error, size, "The startup configuration requires this device");
    const char *argv[] = {executable, "--internal-wireguard", config->remote_root,
        name, role, action, NULL};
    if (snag_child_spawn_host_env(child, argv, env) < 0)
        return snag_errorf(error, size, "Cannot start native WireGuard: %s", strerror(errno));
    return 0;
}

/* A helper sees the same named controller and permissions as the live owner.
 * Supply an environment/file password on stdin, never in argv or tool data. */
static int
ipmi_start(struct snag_child *child, const struct snag_config *config, const json_t *args,
    char **env, char *error, size_t size)
{
    const char *name = snag_json_string(args, "endpoint");
    const json_t *profile = json_object_get(config->ipmi, name);
    const json_t *words = json_object_get(args, "command");
    char digest[SNAG_SHA256_HEX_LEN + 1u], *secret = NULL;
    if (!SNAJPAGENT_IPMI || !*executable || !config->remote_root || !profile ||
        snag_json_digest(profile, digest) < 0)
        return snag_errorf(error, size, "Unknown IPMI controller or unsupported build");
    size_t n = json_array_size(words);
    const char **argv = calloc(n + 7u, sizeof(*argv));
    if (!argv) return -1;
    argv[0] = executable;
    argv[1] = "--internal-ipmi";
    argv[2] = config->remote_root;
    argv[3] = config->source_path;
    argv[4] = digest;
    argv[5] = name;
    for (size_t i = 0u; i < n; ++i) argv[6u + i] = json_string_value(json_array_get(words, i));
    int rc = -1;
    if (snag_ipmi_password(config, profile, &secret) < 0 || (secret && strlen(secret) > 20u)) {
        snag_errorf(error, size, "Controller password unavailable or too long");
    } else if (snag_child_spawn_host_env(child, argv, env) < 0) {
        snag_errorf(error, size, "Cannot start IPMI: %s", strerror(errno));
    } else {
        rc = 0;
        if (secret) {
            size_t length = strlen(secret) + 1u;
            ssize_t sent;
            uint64_t start = snag_monotonic_ms();
            do {
                sent = snag_child_write(child, secret, length);
                if (sent >= 0) break;
                if (errno == EINTR) continue;
                if (errno != EAGAIN && errno != EWOULDBLOCK) break;
                struct snag_child_event event = {child, 2u, SNAG_CHILD_WRITE, 0};
                if (snag_child_wait(&event, 1u, SNAG_WAKE_INVALID, 20) < 0) break;
            } while (snag_monotonic_ms() - start < 1000u);
            if (sent != (ssize_t)length) rc = snag_errorf(error, size, "IPMI helper closed");
        }
    }
    snag_secret_bytes_free(secret);
    free(argv);
    return rc;
}

int
snag_remote_start(struct snag_child *child, const struct snag_response_item *call,
    const struct snag_config *config, char **env, char *error, size_t size)
{
    const json_t *args = call->arguments;
    const json_t *profile = json_object_get(config->remotes, snag_json_string(args, "endpoint"));
    if (!snag_remote_allowed(config, call->name))
        return snag_errorf(error, size, "Remote capability disabled in [remote]");
    if (!strcmp(call->name, "ipmi")) return ipmi_start(child, config, args, env, error, size);
    if (!profile) return snag_errorf(error, size, "Unknown endpoint");
    if (!strcmp(call->name, "wireguard"))
        return wireguard(child, config, profile, snag_json_string(args, "role"),
            snag_json_string(args, "action"), env, error, size);

    if (!strcmp(call->name, "scp"))
        return ssh_start(child, config, profile, snag_json_string(args, "direction"),
            snag_json_string(args, "local"), snag_json_string(args, "remote"), env, error, size);
    return ssh_start(child, config, profile, "exec", snag_json_string(args, "command"),
        NULL, env, error, size);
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
ssh_control(struct snag_config *config, const json_t *profile, const char *verb,
    const char *arg, const char *extra, struct snag_child *master, snag_tool_pump_fn pump,
    void *owner, char *error, size_t size)
{
    struct snag_child one;
    struct snag_child *child = master ? master : &one;
    snag_child_init(child);
    char **env = snag_tools_environment(config);
    if (!env) return -1;
    int rc = ssh_start(child, config, profile, verb, arg, extra, env, error, size);
    snag_environment_entries_free(env);
    if (!rc) {
        snag_child_close_stream(child, 2u);
        rc = wait_child(child, master ? arg : NULL, pump, owner);
    }
    if (!master) snag_child_free(child);
    return rc;
}

static void
release(struct snag_tunnel *t)
{
    snag_child_free(&t->child);
    if (t->control[0]) {
        unlink(t->control);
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
    struct snag_tunnel *t = calloc(1u, sizeof(*t));
    if (!t) return -1;
    snag_child_init(&t->child);
    t->alias = strdup(alias);
    t->active = json_object();
    t->services = json_incref(json_object_get(profile, "services"));
    int rc = -1;
    if (!t->alias || !t->active) goto out;
    memcpy(t->dir, "/tmp/snag-ssh-XXXXXX", sizeof(t->dir));
    if (!mkdtemp(t->dir)) goto out;
    snprintf(t->control, sizeof(t->control), "%s/m", t->dir);
    rc = ssh_control(config, profile, "open", t->control, NULL, &t->child, pump,
        owner, error, size);
    if (rc < 0) {
        if (!*error) snag_errorf(error, size, "SSH did not open; check the host, pin and key");
        goto out;
    }
    t->next = config->tunnels;
    config->tunnels = t;
out:
    if (rc) release(t);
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
    char address[96];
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
    } else {
        int port = (int)json_integer_value(json_object_get(service, reverse ? "remote" : "local"));
        const char *host = json_string_value(json_object_get(service, "bind"));
        snprintf(address, sizeof(address), "%s:%d", host ? host : "127.0.0.1", port);
    }
    if (add && json_object_set_new(t->active, name, json_string(address)) < 0) return -1;
    char *spec = json_dumps(service, JSON_COMPACT);
    int rc = spec ? ssh_control(config, profile, add ? "add" : "remove", address, spec,
        NULL, pump, owner, error, size) : -1;
    free(spec);
    if (rc) {
        if (add) json_object_del(t->active, name);
        if (!*error) snag_errorf(error, size, "SSH route failed; check listener and permissions");
    } else if (!add) {
        json_object_del(t->active, name);
        if (stream) unlink(address);
    }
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
    if (!snag_remote_allowed(config, call->name) ||
        !snag_json_arg_keys(args, service ? "endpoint action service" : "endpoint action",
            "", error, sizeof(error)) || !alias || !action ||
        !snag_json_string(json_object_get(config->remotes, alias), "user") ||
        (service && !name) || !snag_string_in(action, service ? "add remove" : "open close status"))
        goto out;
    if (snag_string_in(action, "remove close") && snag_remote_required(config, alias, name)) {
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
    if (!snag_remote_allowed(config, wg ? "wireguard" : name ? "route" : "ssh_tunnel")) {
        snag_errorf(error, size, "Startup connection disabled in [remote]: %.120s", entry);
        goto out;
    }
    if (wg) {
        const char *device = snag_remote_device(config->remotes, entry);
        if (!device || !SNAJPAGENT_WIREGUARD) goto invalid;
        if (validate) {
            rc = 0;
            goto out;
        }
        struct snag_child child;
        snag_child_init(&child);
        char **env = snag_tools_environment(config);
        if (env && wireguard(&child, config, profile, name, "up", env, error, size) == 0) {
            snag_child_close_stream(&child, 2u);
            rc = wait_child(&child, NULL, pump, owner);
        }
        snag_environment_entries_free(env);
        snag_child_free(&child);
    } else {
        if (!snag_json_string(profile, "user") || (name &&
                !json_object_get(json_object_get(profile, "services"), name))) goto invalid;
        if (validate) {
            rc = SNAJPAGENT_SSH ? 0 : snag_errorf(error, size, "Build lacks native SSH");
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
snag_remote_bind(struct snag_config *config, bool validate, char *error, size_t size)
{
    for (size_t i = 0; validate && i < json_array_size(config->connect); ++i) {
        const char *entry = json_string_value(json_array_get(config->connect, i));
        if (connect_one(config, entry, true, NULL, NULL, error, size) < 0) return -1;
    }
    if (!validate && !snag_remote_allowed(config, "route")) {
        for (struct snag_tunnel *t = config->tunnels; t; t = t->next) {
            if (json_object_size(t->active) && snag_remote_required(config, t->alias, NULL))
                return snag_errorf(error, size,
                    "Remove optional listeners from %s before disabling route", t->alias);
        }
    }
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

bool
snag_remote_open(struct snag_config *config, const char *alias)
{
    struct snag_tunnel **slot = find_tunnel(config, alias);
    return *slot && !snag_child_exited(&(*slot)->child);
}

#else
/* A Windows request has its own managed worker. There is no shared Unix
 * control socket, listener or host interface for an alias to own. */
bool
snag_remote_open(struct snag_config *config, const char *alias)
{
    (void)config;
    (void)alias;
    return false;
}

int
snag_remote_route(struct snag_config *config, const struct snag_response_item *call,
    snag_tool_pump_fn pump, void *owner, json_t **result)
{
    (void)config;
    (void)call;
    (void)pump;
    (void)owner;
    *result = snag_tool_result_terminal(false, "Shared connections unavailable on Windows");
    return *result ? 0 : -1;
}
#endif

bool
snag_remote_required(const struct snag_config *config, const char *alias, const char *name)
{
    size_t n = strlen(alias);
    for (size_t i = 0; i < json_array_size(config->connect); ++i) {
        const char *s = json_string_value(json_array_get(config->connect, i));
        if (!strncmp(alias, s, n) && (!s[n] || s[n] == '/') &&
            (!name || (s[n] && !strcmp(s + n + 1u, name)))) return true;
    }
    return false;
}

/* A name may be pinned by either a required SSH listener or a WireGuard role. */
bool
snag_remote_fixed(const struct snag_config *config, const char *alias)
{
    size_t n = strlen(alias);
    for (size_t i = 0; i < json_array_size(config->connect); ++i) {
        const char *s = json_string_value(json_array_get(config->connect, i));
        if (!strncmp(s, "wireguard:", 10u)) s += 10u;
        if (!strncmp(alias, s, n) && (!s[n] || s[n] == '/')) return true;
    }
    return false;
}

/* Resolve directly against the operator inventory, never against another alias.
 * Separate profile objects keep each SSH control connection private to its name. */
int
snag_remote_restore(struct snag_config *config, json_t *saved)
{
    if (!saved || !config->remote.enabled || !config->remote.resume || !config->inventory)
        return 0;
    json_t *state = json_pack("{s:{},s:[]}", "aliases", "connect");
    json_t *aliases = json_object_get(saved, "aliases");
    if (!state) return -1;
    config->remote_state = state;
    json_decref(config->remotes);
    config->remotes = json_copy(config->inventory);
    if (!config->remotes) return -1;
    for (void *it = json_object_iter(aliases); it; it = json_object_iter_next(aliases, it)) {
        const char *key = json_object_iter_key(it);
        if (!config->remote.endpoints || snag_remote_fixed(config, key)) continue;
        json_t *source = json_object_iter_value(it);
        const char *name = json_string_value(source);
        json_t *profile = name ? json_object_get(config->inventory, name) : NULL;
        if (json_object_set(json_object_get(state, "aliases"), key, source) < 0) return -1;
        if (!profile) json_object_del(config->remotes, key);
        else if (json_object_set_new(config->remotes, key, json_copy(profile)) < 0) return -1;
    }
#ifndef _WIN32
    json_t *entries = json_object_get(saved, "connect");
    for (size_t i = 0; i < json_array_size(entries); ++i) {
        json_t *item = json_array_get(entries, i);
        const char *entry = json_string_value(item);
        const char *key = !strncmp(entry, "wireguard:", 10u) ? entry + 10u : entry;
        size_t len = strcspn(key, "/");
        /* Never fall through to a different machine if an override was rejected. */
        if (json_object_getn(aliases, key, len) &&
            !json_object_getn(json_object_get(state, "aliases"), key, len)) continue;
        const char *device = snag_remote_device(config->remotes, entry);
        if (device && snag_remote_device_required(config, device)) continue;
        char detail[256] = {0};
        if (connect_one(config, entry, true, NULL, NULL, detail, sizeof(detail)) < 0) continue;
        if (json_array_append(json_object_get(state, "connect"), item) < 0) return -1;
    }
#endif
    return 0;
}

#ifndef _WIN32
/* A successful reload retires optional listeners whose permission or target
 * changed. Required connections must still be identical before publication. */
void
snag_remote_prune(struct snag_config *config, const struct snag_config *previous)
{
    struct snag_tunnel **slot = &config->tunnels;
    while (*slot) {
        struct snag_tunnel *t = *slot;
        if (!snag_remote_allowed(config, "ssh_tunnel") ||
            (json_object_size(t->active) && !snag_remote_allowed(config, "route")) ||
            !json_equal(json_object_get(config->remotes, t->alias),
                json_object_get(previous->remotes, t->alias))) remove_tunnel(slot);
        else slot = &t->next;
    }
}

int
snag_remote_connect(struct snag_config *config, snag_tool_pump_fn pump,
    int (*notice)(void *, const char *), void *owner, char *error, size_t size)
{
    if (snag_remote_bind(config, true, error, size) < 0) return -1;
    size_t n = json_array_size(config->connect);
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
    if (snag_remote_bind(config, false, error, size) < 0) return -1;
    /* Required routes are ready. Give each optional connection one attempt;
     * an offline machine must not prevent the owner from closing it. */
    json_t *saved = json_object_get(config->remote_state, "connect");
    for (i = 0u; i < json_array_size(saved); ++i) {
        if (pump(owner, 0u)) return 1;
        const char *entry = json_string_value(json_array_get(saved, i));
        char detail[256] = {0};
        if (!connect_one(config, entry, false, pump, owner, detail, sizeof(detail))) continue;
        if (pump(owner, 0u)) return 1;
        char message[384];
        snprintf(message, sizeof(message), "Could not resume %.96s: %.240s", entry,
            *detail ? detail : "Cannot connect");
        if (notice(owner, message) < 0) return -1;
    }
    return 0;
}

void
snag_remote_close(struct snag_config *config)
{
    while (config->tunnels) remove_tunnel(&config->tunnels);
}
#endif
