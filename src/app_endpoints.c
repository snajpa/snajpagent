/* SPDX-License-Identifier: GPL-2.0-only */
#include "app_internal.h"
#include "tools_remote.h"

#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
static json_t *
copy_state(struct snag_config *config)
{
    return config->remote_state ? json_deep_copy(config->remote_state) :
        json_pack("{s:{},s:[]}", "aliases", "connect");
}

static int
publish(struct app_state *app, json_t *state, char *error, size_t size)
{
    struct snag_config *config = app->config;
    if (!state) return -1;
    if (json_equal(config->remote_state, state)) return 0;
    if (config->remote.resume && snag_app_commit_event(app, "remote_state_updated",
            json_pack("{s:O}", "state", state), error, size) < 0) return -1;
    json_decref(config->remote_state);
    config->remote_state = json_incref(state);
    app->prompt_context.valid = false;
    return 0;
}

/* Closing SSH drops all its listeners. Forgetting the entire endpoint also
 * drops any saved WireGuard roles, without taking a host interface down. */
static void
forget(json_t *entries, const char *alias, bool all)
{
    size_t n = strlen(alias);
    for (size_t i = json_array_size(entries); i; --i) {
        const char *s = json_string_value(json_array_get(entries, i - 1u));
        if (all && !strncmp(s, "wireguard:", 10u)) s += 10u;
        if (!strncmp(s, alias, n) && (!s[n] || s[n] == '/')) json_array_remove(entries, i - 1u);
    }
}

static int
remember(struct app_state *app, const json_t *args, bool wg, char *error, size_t size)
{
    struct snag_config *config = app->config;
    const char *alias = snag_json_string(args, "endpoint");
    const char *action = snag_json_string(args, "action");
    const char *name = snag_json_string(args, wg ? "role" : "service");
    if (!strcmp(action, "status") || !config->remote.resume) return 0;
    bool add = snag_string_in(action, "open add up");
    if (!wg && add && snag_remote_required(config, alias, name)) return 0;
    json_t *state = copy_state(config);
    json_t *entries = json_object_get(state, "connect");
    json_t *entry = json_sprintf("%s%s%s%s", wg ? "wireguard:" : "", alias,
        name ? "/" : "", name ? name : "");
    int rc = -1;
    if (!entry || !entries) goto out;
    if (!name && !add) forget(entries, alias, false);
    const char *device = wg ? snag_remote_device(config->remotes, json_string_value(entry)) : NULL;
    if (add && device && snag_remote_device_required(config, device)) {
        rc = 0;
        goto out;
    }
    for (size_t i = json_array_size(entries); i; --i) {
        json_t *item = json_array_get(entries, i - 1u);
        const char *other = device ? snag_remote_device(config->remotes,
            json_string_value(item)) : NULL;
        if (!json_equal(item, entry) && !(other && !strcmp(other, device))) continue;
        if (add) {
            rc = 0;
            goto out;
        }
        json_array_remove(entries, i - 1u);
    }
    if (add && json_array_append(entries, entry) < 0) goto out;
    rc = publish(app, state, error, size);
out:
    json_decref(state);
    json_decref(entry);
    return rc;
}

int
snag_app_wireguard_result(struct app_state *app, const char *handle, json_t *result,
    char *error, size_t size)
{
    const json_t *args = snag_tools_wireguard(handle, app->config);
    if (!args || !snag_string_in(snag_json_string(result, "status"), "succeeded")) return 0;
    return remember(app, args, true, error, size);
}

static json_t *
names(json_t *object)
{
    json_t *array = json_array();
    for (void *it = json_object_iter(object); it; it = json_object_iter_next(object, it)) {
        if (json_array_append_new(array, json_string(json_object_iter_key(it))) < 0) {
            json_decref(array);
            return NULL;
        }
    }
    return array;
}

static json_t *
summary(struct snag_config *config, const char *filter)
{
    json_t *aliases = json_object_get(config->remote_state, "aliases");
    json_t *saved = json_object_get(config->remote_state, "connect");
    json_t *out = json_pack("{s:o,s:{},s:o,s:o,s:b}", "sources", names(config->inventory),
        "endpoints", "startup", config->connect ? json_incref(config->connect) : json_array(),
        "saved", saved ? json_incref(saved) : json_array(), "resume", (int)config->remote.resume);
    if (!out) return NULL;
    for (void *it = json_object_iter(config->remotes); it;
        it = json_object_iter_next(config->remotes, it)) {
        const char *key = json_object_iter_key(it);
        if (filter && strcmp(filter, key)) continue;
        const char *source = snag_json_string(aliases, key);
        json_t *profile = json_object_iter_value(it);
        json_t *services = snag_remote_allowed(config, "route") ?
            json_object_get(profile, "services") : NULL;
        bool wg = SNAJPAGENT_WIREGUARD && snag_remote_allowed(config, "wireguard");
        json_t *item = json_pack("{s:s,s:b,s:b,s:o,s:b,s:b}", "source", source ? source : key,
            "required", (int)snag_remote_fixed(config, key), "open",
            (int)snag_remote_open(config, key), "services", names(services),
            "wg_client", wg && json_object_get(profile, "wg_client"),
            "wg_server", wg && json_object_get(profile, "wg_server"));
        if (json_object_set_new(json_object_get(out, "endpoints"), key, item) < 0) {
            json_decref(out);
            return NULL;
        }
    }
    return out;
}

static int
change(struct app_state *app, const char *action, const char *alias, const char *source,
    char *error, size_t size)
{
    struct snag_config *config = app->config;
    bool drop = !strcmp(action, "delete");
    bool reset = !strcmp(action, "reset");
    bool only_forget = !strcmp(action, "forget");
    if (!only_forget && snag_remote_fixed(config, alias))
        return snag_errorf(error, size, "The startup configuration requires this endpoint");
    if (!only_forget && snag_remote_open(config, alias))
        return snag_errorf(error, size, "Close the SSH tunnel before changing this name");
    json_t *profile = json_object_get(config->inventory, source ? source : alias);
    if (source && !profile) return snag_errorf(error, size, "Unknown configured source");
    if (drop && !json_object_get(config->remotes, alias))
        return snag_errorf(error, size, "Unknown endpoint");
    json_t *state = copy_state(config);
    json_t *aliases = json_object_get(state, "aliases");
    json_t *next = json_copy(config->remotes);
    int rc = -1;
    if (!state || !next) goto out;
    if (!only_forget) {
        if (reset || (drop && !profile)) json_object_del(aliases, alias);
        else if (json_object_set_new(aliases, alias, drop ? json_null() : json_string(source)) < 0)
            goto out;
        if (drop || !profile) json_object_del(next, alias);
        else if (json_object_set_new(next, alias, json_copy(profile)) < 0) goto out;
    }
    forget(json_object_get(state, "connect"), alias, true);
    if (publish(app, state, error, size) < 0) goto out;
    json_decref(config->remotes);
    config->remotes = json_incref(next);
    rc = 0;
out:
    json_decref(next);
    json_decref(state);
    return rc;
}

int
snag_app_endpoints(struct app_state *app, const struct snag_response_item *call,
    json_t **result, char *error, size_t size)
{
    struct snag_config *config = app->config;
    const json_t *args = call->arguments;
    const char *action = snag_json_string(args, "action");
    const char *alias = snag_json_string(args, "endpoint");
    const char *source = snag_json_string(args, "source");
    const char *failure = NULL;
    if (!snag_remote_allowed(config, call->name) || !json_object_size(config->inventory))
        failure = "Endpoint management unavailable";
    else if (app->session.active_read_only &&
        (strcmp(call->name, "endpoints") || !snag_string_in(action, "list show")))
        failure = "This turn is read-only. Use list or show.";
    else if (strcmp(call->name, "endpoints")) {
        int rc = snag_remote_route(config, call, snag_app_active_input_pump, app, result);
        if (rc || !snag_string_in(snag_json_string(*result, "status"), "succeeded")) return rc;
        if (!remember(app, args, false, error, size)) return 0;
        json_decref(*result);
        failure = "Connection changed, but saving its resume state failed.";
    } else if (!snag_json_arg_keys(args, "action", "endpoint source", error, size) ||
        !snag_string_in(action, "list show set delete reset forget") ||
        (!strcmp(action, "list") ? alias != NULL : !snag_remote_name(alias)) ||
        (!strcmp(action, "set") ? !snag_remote_name(source) : source != NULL))
        failure = "Use list, show, set, delete, reset or forget. Only set takes a source.";
    else if (!strcmp(action, "show") && !json_object_get(config->remotes, alias))
        failure = "Unknown endpoint";
    else if (!snag_string_in(action, "list show") &&
        change(app, action, alias, source, error, size) < 0)
        failure = *error ? error : "Cannot update endpoint";
    json_t *info = failure ? NULL : summary(config, alias);
    char *text = info ? json_dumps(info, JSON_COMPACT | JSON_ENSURE_ASCII) : NULL;
    json_decref(info);
    *result = snag_tool_result_terminal(text != NULL,
        text ? text : failure ? failure : "Cannot inspect endpoints");
    free(text);
    return *result ? 0 : -1;
}
#endif
