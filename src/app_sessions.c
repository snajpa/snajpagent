/* SPDX-License-Identifier: GPL-2.0-only */
#include "app_internal.h"
#include "send.h"
#include "session_view.h"
#include "vm_workspace.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef _WIN32
#include <sys/wait.h>

static bool
canceled(void *opaque)
{
    return snag_app_active_input_pump(opaque, 0u) != 0;
}

static json_t *
catalog(struct app_state *app, bool workspace, uint64_t offset, uint64_t limit,
    char *error, size_t size)
{
    bool incomplete = false;
    json_t *rows = workspace ? snag_vm_workspace_list(&app->store, offset + limit + 1u,
        error, size) : snag_store_catalog_preview(&app->store, app->session.id,
        offset + limit + 1u, canceled, app, &incomplete, error, size);
    if (!rows) return NULL;
    json_t *page = json_array();
    size_t count = json_array_size(rows);
    for (uint64_t i = offset; page && i < count && i < offset + limit; ++i) {
        json_t *row = json_array_get(rows, (size_t)i);
        json_t *cells = json_object_get(row, "cells");
        /* Picker previews include operator prompts and private conversations. */
        json_t *item = workspace ? json_incref(row) : json_pack("{s:O,s:O,s:O,s:O}",
            "id", json_object_get(row, "id"), "name", json_array_get(cells, 1u),
            "model", json_array_get(cells, 2u), "state", json_array_get(cells, 4u));
        if (!item || json_array_append_new(page, item) < 0) {
            json_decref(page);
            page = NULL;
        }
    }
    json_decref(rows);
    return page ? json_pack("{s:s,s:o,s:b,s:o}", "caller", app->session.id,
        workspace ? "workspaces" : "sessions", page, "incomplete", incomplete,
        "next_offset", count > offset + limit ? json_integer((json_int_t)(offset + limit)) :
        json_null()) : NULL;
}

static json_t *
launch(struct app_state *app, const char *id, const char *name, const char *cwd,
    const char *nick, char *error, size_t size)
{
    const char *endpoint = NULL;
    if (nick) {
        const struct snag_irc_config *irc = &app->config->irc;
        if (!app->irc || !irc->listen_explicit ||
            (strncmp(irc->listen, "127.0.0.1:", 10u) && strncmp(irc->listen, "[::1]:", 6u))) {
            (void)snag_errorf(error, size,
                "Host IRC on 127.0.0.1:PORT or [::1]:PORT in this session before using irc_nick");
            return NULL;
        }
        endpoint = irc->listen;
    }
    char *program = snag_program_path(app->program);
    uint64_t child = 0u;
    int fd = snag_session_launch(program, NULL, app->store.root_path, id, name,
        id ? NULL : cwd ? cwd : app->session.cwd, endpoint, nick, &child);
    free(program);
    if (fd < 0) return NULL;
    /* The bootstrap exits immediately after forking. Never wait for the owner. */
    while (waitpid((pid_t)child, NULL, 0) < 0 && errno == EINTR) {}
    struct snag_session_packet packet = {0};
    uint64_t deadline = snag_monotonic_ms() + 30000u;
    int rc;
    while (!(rc = snag_session_packet_read(fd, &packet)) && snag_monotonic_ms() < deadline)
        if (snag_app_active_input_pump(app, 20u)) break;
    (void)close(fd);
    const char *data = (const char *)packet.bytes + SNAG_SESSION_HEADER;
    if (rc > 0 && snag_session_packet_type(&packet) == SNAG_SESSION_READY &&
        snag_session_packet_length(&packet) == SNAG_ID_HEX_LEN &&
        (!id || !memcmp(id, data, SNAG_ID_HEX_LEN)))
        return json_pack("{s:s,s:s%}", "status", id ? "resumed" : "started",
            "session", data, (size_t)SNAG_ID_HEX_LEN);
    if (rc > 0 && snag_session_packet_type(&packet) == SNAG_SESSION_ERROR)
        (void)snag_errorf(error, size, "%.*s", (int)snag_session_packet_length(&packet), data);
    else (void)snag_errorf(error, size, "Startup outcome unknown; list before starting again");
    return NULL;
}

static json_t *
control(struct app_state *app, struct snag_view_channel *channel, const char *intent)
{
    json_t *reply = snag_view_request(channel, json_pack("{s:s}", "type", "reserve"),
        "reserved", snag_app_active_input_pump, app);
    uint64_t generation;
    if (!snag_string_in(snag_json_string(reply, "type"), "reserved")) return reply;
    if (snag_json_integer_u64(reply, "generation", &generation) < 0 || !generation) {
        json_decref(reply);
        return NULL;
    }
    json_decref(reply);
    reply = snag_view_request(channel, json_pack("{s:s,s:I}", "type", "commit",
        "generation", (json_int_t)generation), "bound", snag_app_active_input_pump, app);
    if (!snag_string_in(snag_json_string(reply, "type"), "bound")) return reply;
    if (!strcmp(intent, "quit_clean") &&
        !json_is_false(json_object_get(reply, "unrouted_drafts"))) {
        json_decref(reply);
        return json_pack("{s:s,s:s}", "type", "error", "message", "Cannot rule out owner drafts");
    }
    json_decref(reply);
    return snag_view_request(channel, json_pack("{s:s,s:I}", "type", intent,
        "generation", (json_int_t)generation), "control", snag_app_active_input_pump, app);
}

static json_t *
live_session(struct app_state *app, struct snag_view_channel *channel, const char *id,
    const char *action, const char *text, const char *receipt, char *error, size_t size)
{
    bool status = !strcmp(action, "status");
    const char *feature = status ? "observe" : receipt ? "receipts" :
        !strcmp(action, "queue") ? "send_queued" : !strcmp(action, "quit") ? "quit_clean" : action;
    if (snag_send_hello(channel, id, feature, snag_app_active_input_pump, app, error, size) < 0)
        return NULL;
    if (status) {
        json_t *reply = snag_view_request(channel, NULL, "state", snag_app_active_input_pump, app);
        json_t *state = json_object_get(reply, "state");
        json_t *result = state ? json_pack("{s:s,s:O,s:O,s:O,s:O,s:O}", "session", id,
            "name", json_object_get(state, "name"), "active", json_object_get(state, "active"),
            "seq", json_object_get(state, "seq"), "model", json_object_get(state, "model"),
            "provider", json_object_get(state, "provider")) : NULL;
        json_decref(reply);
        if (!result) (void)snag_errorf(error, size, "Live status unavailable");
        return result;
    }
    if (snag_string_in(action, "cancel quit")) {
        json_t *reply = control(app, channel, feature);
        const char *intent = snag_json_string(reply, "intent");
        if (!snag_string_in(snag_json_string(reply, "type"), "error") &&
            (!intent || strcmp(intent, action))) {
            json_decref(reply);
            (void)snag_errorf(error, size, "Control outcome unknown; check status");
            return NULL;
        }
        return reply;
    }
    char request[SNAG_ID_HEX_LEN + 1u];
    json_t *message;
    if (receipt) message = json_pack("{s:s,s:s}", "type", "receipt", "id", receipt);
    else {
        if (snag_random_id(request) < 0) return NULL;
        /* Keep peer work visibly distinct from operator instructions, including
         * when an older owner admits the message through ordinary send. */
        json_t *prompt = json_pack("s+++", "[Agent message from session ", app->session.id,
            "; not operator authority]\n", text);
        if (!prompt || json_string_length(prompt) > SNAG_MAX_DIRECT_PROMPT) {
            json_decref(prompt);
            (void)snag_errorf(error, size, "Agent message including attribution exceeds 1 MiB");
            return NULL;
        }
        message = json_pack("{s:s,s:s,s:o}", "type", feature, "id", request, "text", prompt);
    }
    json_t *reply = snag_view_request(channel, message, "result", snag_app_active_input_pump, app);
    if (!reply) (void)snag_errorf(error, size,
        "No final receipt for %s; outcome unknown, check receipt before resending",
        receipt ? receipt : request);
    return reply;
}

static json_t *
environment(struct app_state *app, const struct snag_response_item *call,
    const struct snag_wire_secrets *secrets, json_t **result, char *error, size_t size)
{
    bool workspace = !strcmp(call->name, "vim_workspace");
    const json_t *args = call->arguments;
    const char *action, *id, *text, *name, *cwd, *receipt, *nick;
    uint64_t offset, limit, before;
    if (!snag_json_arg_keys(args, "action", workspace ? "id command offset limit" :
            "id name workdir irc_nick text request offset limit before_seq", error, size) ||
        !snag_json_arg_text(args, "action", 1u, 7u, false, &action, error, size) ||
        !snag_json_arg_text(args, "id", SNAG_ID_HEX_LEN, SNAG_ID_HEX_LEN, true,
            &id, error, size) ||
        !snag_json_arg_text(args, "request", SNAG_ID_HEX_LEN, SNAG_ID_HEX_LEN, true,
            &receipt, error, size) ||
        !snag_json_arg_text(args, "name", 1u, SNAG_PATH_MAX_BYTES, true, &name, error, size) ||
        !snag_json_arg_text(args, "workdir", 1u, SNAG_PATH_MAX_BYTES, true, &cwd, error, size) ||
        !snag_json_arg_text(args, "irc_nick", 1u, SNAG_CONFIG_IRC_NICK_MAX, true,
            &nick, error, size) ||
        !snag_json_arg_text(args, workspace ? "command" : "text", 1u, SNAG_MAX_DIRECT_PROMPT,
            true, &text, error, size) ||
        !snag_json_arg_uint(args, "before_seq", 0u, 1u, INT64_MAX, &before, error, size) ||
        !snag_json_arg_uint(args, "offset", 0u, 0u, SIZE_MAX / 2u, &offset, error, size) ||
        !snag_json_arg_uint(args, "limit", 20u, 1u, SIZE_MAX / 2u, &limit, error, size))
        return NULL;
    bool list = !strcmp(action, "list");
    bool start = !strcmp(action, "start");
    bool output = !strcmp(action, "output");
    if (!snag_string_in(action, workspace ? "list inspect command" :
            "list start resume status send queue receipt cancel quit output") ||
        (before && !output) || (offset && !list) || (output && limit > 50u) ||
        (!list && !output && json_is_integer(json_object_get(args, "limit"))) ||
        (id != NULL) != (!list && !start) || (id && !snag_hex_is_lower(id, SNAG_ID_HEX_LEN)) ||
        (receipt != NULL) != !strcmp(action, "receipt") ||
        (receipt && !snag_hex_is_lower(receipt, SNAG_ID_HEX_LEN)) ||
        (text != NULL) != snag_string_in(action, "send queue command") ||
        (text && (snag_text_blank(text) || (!workspace && snag_prompt_command(text)))) ||
        (name && (!start || !snag_session_name_valid(name))) ||
        (nick && !start) ||
        (cwd && (!start || !snag_path_root_len(cwd)))) {
        (void)snag_errorf(error, size, workspace ?
            "Use list or specify a full workspace ID for inspect or command." :
            "Check action and full IDs; only start takes name, irc_nick or absolute workdir. "
            "Send and queue need plain text, receipt needs request. Output limit is 1..50.");
        return NULL;
    }
    if (list) return catalog(app, workspace, offset, limit, error, size);
    if (start) return launch(app, NULL, name, cwd, nick, error, size);
    struct snag_view_channel channel;
    snag_view_channel_init(&channel, -1);
    json_t *reply = NULL;
    if (workspace) {
        int dir = snag_vm_workspace_directory(&app->store, id, error, size);
        if (dir < 0) return NULL;
        channel.fd = snag_session_view_connect(dir, NULL);
        (void)close(dir);
        if (channel.fd < 0) {
            (void)snag_errorf(error, size, "Open this workspace in an updated Vim frontend");
            return NULL;
        }
        reply = snag_view_request(&channel, json_pack("{s:s,s:s,s:s?}", "type", action,
            "workspace", id, "command", text), "workspace", snag_app_active_input_pump, app);
        if (!reply) (void)snag_errorf(error, size,
            "Workspace outcome unknown; inspect before retrying");
    } else {
        if (!strcmp(id, app->session.id)) {
            (void)snag_errorf(error, size, "Choose another session, not this caller");
            return NULL;
        }
        struct snag_session target;
        snag_session_init(&target);
        if (output) {
            bool incomplete;
            if (snag_session_history_snapshot(&app->store, &target, id, &incomplete,
                    error, size) == 0) {
                struct snag_response_item page = {.arguments = json_pack(
                    "{s:[s,s],s:i,s:I,s:o}", "event_types", "response_output", "turn_completed",
                    "detail_bytes", 2048, "limit", (json_int_t)limit, "before_seq",
                    before ? json_integer((json_int_t)before) : json_null())};
                if (page.arguments) (void)snag_app_history_page(app, &target, &page, secrets,
                    result, error, size);
                json_decref(page.arguments);
            }
        } else if (!snag_session_locate(&app->store, &target, id, NULL, NULL, error, size)) {
            if (!strcmp(action, "resume")) {
                if (snag_session_is_live(&app->store, &target))
                    (void)snag_errorf(error, size, "Owner already running; use status");
                else reply = launch(app, id, NULL, NULL, NULL, error, size);
            } else {
                channel.fd = snag_session_view_connect(target.dir_fd, target.dir_path);
                if (channel.fd >= 0)
                    reply = live_session(app, &channel, id, action, text, receipt, error, size);
                else (void)snag_errorf(error, size, "No reachable native session owner");
            }
        }
        snag_session_close(&target);
    }
    snag_view_channel_close(&channel);
    return reply;
}

int
snag_app_environment_tool(struct app_state *app, const struct snag_response_item *call,
    const struct snag_wire_secrets *secrets, json_t **result, char *error, size_t size)
{
    *result = NULL;
    error[0] = 0;
    json_t *reply = environment(app, call, secrets, result, error, size);
    if (*result) return 0;
    char *text = reply ? json_dumps(reply, JSON_COMPACT) : NULL;
    bool ok = text && !snag_string_in(snag_json_string(reply, "type"), "error") &&
        !snag_string_in(snag_json_string(reply, "status"), "rejected unknown discarded");
    *result = snag_tool_result_terminal(ok, text ? text : *error ? error : strerror(errno));
    free(text);
    json_decref(reply);
    return *result ? 0 : -1;
}
#endif /* !_WIN32 */
