/* SPDX-License-Identifier: GPL-2.0-only */
#include "tools_remote.h"
#include "convert.h"
#include "media.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char script[] = {
#include "../build/vnc.py.inc"
    0
};

static bool
vnc_arguments(const json_t *args, char *error, size_t size)
{
    const char *action = snag_json_string(args, "action");
    const char *fields[] = {"key", "text", "x", "y"};
    if (!snag_json_arg_keys(args, "action endpoint", "key text x y", error, size)) return false;
    for (size_t i = 0u; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        const json_t *value = json_object_get(args, fields[i]);
        const char *owner = i == 0 ? "key" : i == 1 ? "type" : "click";
        if (value && !json_is_null(value) && (!action || strcmp(action, owner))) return false;
    }
    if (snag_string_in(action, "screen connect")) return true;
    if (snag_string_in(action, "key type")) {
        bool key = !strcmp(action, "key");
        const char *text;
        return snag_json_arg_text(args, key ? "key" : "text", 1u,
            SNAG_CONFIG_FILE_MAX, false, &text, error, size);
    }
    uint64_t x;
    uint64_t y;
    return action && !strcmp(action, "click") &&
        snag_json_integer_u64(args, "x", &x) == 0 && x <= UINT16_MAX &&
        snag_json_integer_u64(args, "y", &y) == 0 && y <= UINT16_MAX;
}

int
snag_vnc(const struct snag_response_item *call, const struct snag_config *config,
    struct snag_session *session, snag_tool_pump_fn pump, void *opaque, snag_wake_fd wake,
    json_t **result)
{
    char message[512] = "Invalid VNC request or endpoint without vnc_port";
    const json_t *args = call->arguments;
    const char *name = snag_json_string(args, "endpoint");
    const json_t *profile = name ? json_object_get(config->remotes, name) : NULL;
    int port = (int)json_integer_value(json_object_get(profile, "vnc_port"));
    const char *user = snag_json_string(profile, "vnc_user");
    const char *host = snag_json_string(profile, "host");
    struct snag_ssh ssh = {0};
    struct snag_buf request = {.max = SNAG_CONFIG_FILE_MAX};
    struct snag_buf password = {.max = SNAG_PATH_MAX_BYTES};
    struct snag_buf frame = {.max = SNAG_MEDIA_REQUEST_MAX + 4u};
    char *python = NULL;
    char *program = NULL;
    char service[16];
    char target[32];
    int rc = -1;
    *result = NULL;
    if (!port || !host || !vnc_arguments(args, message, sizeof(message))) goto out;
    bool screen = !strcmp(snag_json_string(args, "action"), "screen");
    python = snag_path_join(config->remote_root, "vnc/bin/python");
    if (!python || snag_file_executable(python) < 0) {
        snprintf(message, sizeof(message), "Set up the dotdir vnc Python environment first");
        goto out;
    }
    if (snag_json_append(args, &request) < 0 || snag_buf_terminate(&request) < 0 ||
        snag_buf_printf(&password, "%s/%s.vnc", config->remote_root, name) < 0 ||
        snag_buf_terminate(&password) < 0) goto out;
    snprintf(service, sizeof(service), "%d", port);
    const char *argv[48] = {python, "-I", "-B", "-c", script, (char *)request.data,
        host, service, user ? user : "", (char *)password.data};
    if (!json_is_true(json_object_get(profile, "vnc_direct"))) {
        if (snag_ssh_options(&ssh, config, profile, false, message, sizeof(message)) < 0) goto out;
        program = snag_find_program("ssh");
        if (!program) {
            snprintf(message, sizeof(message), "OpenSSH client is unavailable");
            goto out;
        }
        snprintf(target, sizeof(target), "127.0.0.1:%d", port);
        ssh.args[0] = program;
        ssh.args[ssh.count++] = "-W";
        ssh.args[ssh.count++] = target;
        ssh.args[ssh.count++] = host;
        memcpy(argv + 10, ssh.args, ssh.count * sizeof(*argv));
    }
    rc = snag_capture_desktop(argv, session->dir_path, &frame, pump, opaque, wake,
        message, sizeof(message));
    if (rc) goto out;
    rc = -1;
    if (frame.len < 4u || (screen ? frame.len < 12u ||
            memcmp(frame.data + 4, "\211PNG\r\n\032\n", 8u) : frame.len != 4u)) {
        snprintf(message, sizeof(message), "Incomplete VNC reply");
        goto out;
    }
    unsigned int width = frame.data[0] * 256u + frame.data[1];
    unsigned int height = frame.data[2] * 256u + frame.data[3];
    snprintf(message, sizeof(message), "VNC %s: %ux%u desktop. Connection closed.",
        snag_json_string(args, "action"), width, height);
    if (screen) {
        json_t *asset = NULL;
        if (snag_media_save(session->dir_fd, frame.data + 4, frame.len - 4u, "image/png", &asset,
                message, sizeof(message)) < 0) goto out;
        snprintf(message, sizeof(message), "VNC desktop %ux%u, image asset:%s. "
            "Use desktop coordinates for input.", width, height, snag_json_string(asset, "id"));
        *result = snag_tool_result_terminal(true, message);
        if (!*result || snag_json_set_new(*result, "content",
                json_pack("[{s:s,s:O}]", "type", "input_image", "asset", asset)) < 0) {
            (void)snag_media_discard(session->dir_fd, asset);
            json_decref(*result);
            *result = NULL;
            snprintf(message, sizeof(message), "Cannot retain desktop image");
        } else rc = 0;
        json_decref(asset);
    } else rc = 0;
out:
    if (!*result) *result = snag_tool_result_terminal(rc == 0, message);
    snag_ssh_free(&ssh);
    snag_buf_free(&frame);
    snag_buf_free(&password);
    snag_buf_free(&request);
    free(program);
    free(python);
    return !*result ? -1 : rc == 2 ? 2 : 0;
}
