/* SPDX-License-Identifier: GPL-2.0-only */
#include "tools_remote.h"

#if SNAJPAGENT_VNC
#include "fs.h"
#include "net.h"
#include "http.h"
#include "media.h"
#include "process_host.h"
#include "store.h"
#include "vnc_rfb.h"

#include <errno.h>
#include <mbedtls/platform_util.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

struct vnc_connection {
    struct snag_child ssh;
    bool via_ssh, stderr_closed;
    CURL *dial;
    CURLM *multi;
    curl_socket_t socket;
    snag_wake_fd wake;
    snag_tool_pump_fn pump;
    void *opaque;
    uint64_t deadline;
    const char *error;
    int interrupted;
};

static int
vnc_checkpoint(void *opaque)
{
    struct vnc_connection *c = opaque;
    if (c->pump) c->interrupted = c->pump(c->opaque, 0u);
    if (c->interrupted) {
        c->error = "VNC interrupted; check the desktop before repeating input";
        return -1;
    }
    if (snag_monotonic_ms() < c->deadline) return 0;
    c->error = "VNC timed out; check the desktop before repeating input";
    return -1;
}

static int
vnc_wait(struct vnc_connection *c, bool reading)
{
    snag_socket_event net[] = {{c->socket, reading ? SNAG_NET_READ : SNAG_NET_WRITE, 0},
        {c->wake, SNAG_NET_READ, 0}};
    struct snag_child_event pipes[] = {
        {&c->ssh, reading ? 0u : 2u, reading ? SNAG_CHILD_READ : SNAG_CHILD_WRITE, 0},
        {&c->ssh, 1, SNAG_CHILD_READ, 0}};
    for (;;) {
        if (vnc_checkpoint(c) < 0) return -1;
        int rc = c->via_ssh ? snag_child_wait(pipes, c->stderr_closed ? 1u : 2u, c->wake, 20) :
            snag_socket_poll(net, 2u, 20);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pipes[1].revents && !c->stderr_closed) {
            char discard[1024];
            ssize_t n = snag_child_read(&c->ssh, 1, discard, sizeof(discard));
            if (!n || (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                snag_child_close_stream(&c->ssh, 1);
                c->stderr_closed = true;
            }
        }
        if (pipes[0].revents || net[0].revents) return 0;
    }
}

static int
vnc_transfer(struct vnc_connection *c, unsigned char *dst, const unsigned char *src, size_t len)
{
    while (len) {
        if (vnc_wait(c, dst != NULL) < 0) return -1;
        ssize_t n;
        if (c->via_ssh) {
            n = dst ? snag_child_read(&c->ssh, 0, dst, len) : snag_child_write(&c->ssh, src, len);
        } else {
            n = dst ? snag_socket_recv(c->socket, dst, len) : snag_socket_send(c->socket, src, len);
        }
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            c->error = "VNC operation failed: desktop connection closed";
            return -1;
        }
        if (dst) dst += n;
        else src += n;
        len -= (size_t)n;
    }
    return 0;
}

static int
vnc_read(void *opaque, void *data, size_t size)
{
    return vnc_transfer(opaque, data, NULL, size);
}

static int
vnc_write(void *opaque, const void *data, size_t size)
{
    return vnc_transfer(opaque, NULL, data, size);
}

static int
vnc_direct(struct vnc_connection *c, const char *host, int port)
{
    struct snag_buf authority = {.max = SNAG_PATH_MAX_BYTES + 32u};
    struct curl_waitfd wake = {.fd = c->wake, .events = CURL_WAIT_POLLIN};
    int rc = -1;
    if (vnc_checkpoint(c) < 0 || snag_http_init() != CURLE_OK) goto out;
    const char *format = strchr(host, ':') ? "http://[%s]:%d/" : "http://%s:%d/";
    if (snag_buf_printf(&authority, format, host, port) < 0 || snag_buf_terminate(&authority) < 0) {
        goto out;
    }

    /* CONNECT_ONLY uses libcurl's resolver and TCP connect; it sends no HTTP bytes.
     * Suppress environment proxies: direct mode dials exactly the configured host. */
    c->dial = curl_easy_init();
    c->multi = curl_multi_init();
    if (!c->dial || !c->multi ||
        curl_easy_setopt(c->dial, CURLOPT_URL, (const char *)authority.data) != CURLE_OK ||
        curl_easy_setopt(c->dial, CURLOPT_CONNECT_ONLY, 1L) != CURLE_OK ||
        curl_easy_setopt(c->dial, CURLOPT_PROXY, "") != CURLE_OK ||
        curl_easy_setopt(c->dial, CURLOPT_NOSIGNAL, 1L) != CURLE_OK ||
        curl_easy_setopt(c->dial, CURLOPT_TCP_NODELAY, 1L) != CURLE_OK ||
        curl_multi_add_handle(c->multi, c->dial) != CURLM_OK) goto out;

    for (;;) {
        int running;
        if (vnc_checkpoint(c) < 0 || curl_multi_perform(c->multi, &running) != CURLM_OK) goto out;
        if (!running) break;
        unsigned int count = wake.fd == CURL_SOCKET_BAD ? 0u : 1u;
        if (curl_multi_poll(c->multi, count ? &wake : NULL, count, 20, NULL) != CURLM_OK) goto out;
    }
    int remaining;
    CURLMsg *message = curl_multi_info_read(c->multi, &remaining);
    if (message && message->msg == CURLMSG_DONE && message->data.result == CURLE_OK &&
        curl_easy_getinfo(c->dial, CURLINFO_ACTIVESOCKET, &c->socket) == CURLE_OK &&
        c->socket != CURL_SOCKET_BAD) rc = 0;
out:
    snag_buf_free(&authority);
    if (rc < 0 && !c->error) c->error = "Cannot connect to configured VNC desktop";
    return rc;
}

static int
vnc_ssh(struct vnc_connection *c, const struct snag_config *config, const json_t *profile,
    const char *dir, int port, char *error, size_t size)
{
    char *env[8] = {0};
    size_t count = 0;
    int rc = -1;
    /* Keep the VNC worker's previous environment boundary, including the SSH agent. */
    const char *inherit[] = {"SSH_AUTH_SOCK"};
    for (size_t i = 0; i < sizeof(inherit) / sizeof(*inherit); ++i) {
        char *value = snag_environment(inherit[i]);
        if (!value) continue;
        struct snag_buf entry = {.max = SNAG_PATH_MAX_BYTES + 64u};
        int added = snag_buf_printf(&entry, "%s=%s", inherit[i], value);
        free(value);
        if (added < 0 || snag_buf_terminate(&entry) < 0) {
            snag_buf_free(&entry);
            goto out;
        }
        env[count++] = (char *)entry.data;
    }
    const char *private_vars[] = {"HOME", "TMPDIR", "TMP", "TEMP"};
    for (size_t i = 0; i < sizeof(private_vars) / sizeof(*private_vars); ++i) {
        struct snag_buf entry = {.max = SNAG_PATH_MAX_BYTES + 64u};
        if (snag_buf_printf(&entry, "%s=%s", private_vars[i], dir) < 0 ||
            snag_buf_terminate(&entry) < 0) {
            snag_buf_free(&entry);
            goto out;
        }
        env[count++] = (char *)entry.data;
    }
    env[count++] = snag_strdup_checked("LC_ALL=C", 32u);
    if (!env[count - 1] || vnc_checkpoint(c) < 0) goto out;
    if (snag_ssh_desktop(&c->ssh, config, profile, port, env, error, size) < 0) goto out;
    c->via_ssh = true;
    rc = 0;
out:
    for (size_t i = 0; i < count; ++i) free(env[i]);
    return rc;
}

/* The extra byte detects an overlong file without reading unbounded data. */
#define SNAG_VNC_PASSWORD_CAP 16385u

static int
vnc_password(const char *root, const char *name, const char *user,
    unsigned char password[SNAG_VNC_PASSWORD_CAP], char *error, size_t size)
{
    struct snag_buf path = {.max = SNAG_PATH_MAX_BYTES};
    if (snag_buf_printf(&path, "%s/%s.vnc", root, name) < 0 || snag_buf_terminate(&path) < 0) {
        snag_buf_free(&path);
        return snag_errorf(error, size, "Cannot open configured VNC password file");
    }
    int fd = snag_open_read_security_at(-1, (const char *)path.data, false);
    snag_buf_free(&path);
    snag_file_info st;
    struct snag_file_privacy access;
    size_t read_size = 0;
    if (fd < 0 || snag_fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        snag_fd_privacy(fd, &access) < 0 || !access.effective_owner || !access.private_access)
        goto inaccessible;
    while (read_size < SNAG_VNC_PASSWORD_CAP) {
        ssize_t n = read(fd, password + read_size, SNAG_VNC_PASSWORD_CAP - read_size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) goto inaccessible;
        if (!n) break;
        read_size += (size_t)n;
    }
    close(fd);
    if (!read_size || read_size == SNAG_VNC_PASSWORD_CAP ||
        !snag_utf8_valid(password, read_size, true)) {
        return snag_errorf(error, size, "Invalid VNC password file");
    }
    while (read_size && (password[read_size - 1] == '\r' || password[read_size - 1] == '\n')) {
        --read_size;
    }
    password[read_size] = 0;
    if (!read_size || (user && (strlen(user) >= 64u || read_size >= 64u))) {
        return snag_errorf(error, size, "Invalid VNC credential length");
    }
    if (!user) {
        bool ascii = true;
        for (size_t i = 0; i < read_size; ++i) ascii = ascii && password[i] < 128u;
        if (read_size > 8u || !ascii) {
            return snag_errorf(error, size,
                "Use up to eight ASCII characters for classic VNC or set vnc_user");
        }
    }
    return 0;
inaccessible:
    if (fd >= 0) close(fd);
    return snag_errorf(error, size,
        "Provide a private, owned endpoint.vnc password file in the dotdir");
}

static int
vnc_action(struct snag_rfb *rfb, const json_t *args, struct snag_buf *frame)
{
    const char *action = snag_json_string(args, "action");
    if (!strcmp(action, "connect")) return 0;
    if (!strcmp(action, "screen")) return snag_rfb_screen(rfb, frame);
    int rc;
    if (!strcmp(action, "click")) {
        rc = snag_rfb_click(rfb, (uint16_t)json_integer_value(json_object_get(args, "x")),
            (uint16_t)json_integer_value(json_object_get(args, "y")));
    } else if (!strcmp(action, "key")) {
        rc = snag_rfb_key(rfb, snag_json_string(args, "key"));
    } else {
        rc = snag_rfb_type(rfb, snag_json_string(args, "text"));
    }
    return rc < 0 ? rc : snag_rfb_confirm(rfb);
}

static int
vnc_result(struct snag_session *session, const char *action, const struct snag_rfb *rfb,
    const struct snag_buf *frame, char *message, size_t size, json_t **result)
{
    if (strcmp(action, "screen")) {
        snprintf(message, size, "VNC %s: %ux%u desktop. Connection closed.", action,
            rfb->width, rfb->height);
        return 0;
    }
    json_t *asset = NULL;
    if (snag_media_save(session->dir_fd, frame->data, frame->len, "image/png", &asset,
            message, size) < 0) return -1;
    snprintf(message, size, "VNC desktop %ux%u, image asset:%s. "
        "Use desktop coordinates for input.", rfb->width, rfb->height,
        snag_json_string(asset, "id"));
    *result = snag_tool_result_terminal(true, message);
    int rc = 0;
    if (!*result || snag_json_set_new(*result, "content",
            json_pack("[{s:s,s:O}]", "type", "input_image", "asset", asset)) < 0) {
        (void)snag_media_discard(session->dir_fd, asset);
        json_decref(*result);
        *result = NULL;
        snprintf(message, size, "Cannot retain desktop image");
        rc = -1;
    }
    json_decref(asset);
    return rc;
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
    struct vnc_connection conn = {.socket = CURL_SOCKET_BAD, .wake = wake, .pump = pump,
        .opaque = opaque, .deadline = snag_monotonic_ms() + 45000u};
    struct snag_rfb rfb = {.opaque = &conn, .read = vnc_read, .write = vnc_write,
        .checkpoint = vnc_checkpoint};
    struct snag_buf frame = {.max = SNAG_MEDIA_REQUEST_MAX};
    unsigned char password[SNAG_VNC_PASSWORD_CAP];
    int rc = -1;
    *result = NULL;
    snag_child_init(&conn.ssh);
    if (!port || !host || !config->remote_root ||
        !vnc_arguments(args, message, sizeof(message))) goto out;
    if (!snag_remote_allowed(config, "vnc") || (!snag_remote_allowed(config, "ssh") &&
            !json_is_true(json_object_get(profile, "vnc_direct")))) {
        strcpy(message, "Desktop access disabled in [remote]");
        goto out;
    }
    const char *source = snag_json_string(json_object_get(config->remote_state, "aliases"), name);
    if (vnc_password(config->remote_root, source ? source : name, user, password, message,
            sizeof(message)) < 0) {
        goto out;
    }
    strcpy(message, "VNC operation failed");
    if (json_is_true(json_object_get(profile, "vnc_direct"))) {
        if (vnc_direct(&conn, host, port) < 0) goto out;
    } else if (vnc_ssh(&conn, config, profile, session->dir_path, port, message,
            sizeof(message)) < 0) goto out;

    rc = snag_rfb_connect(&rfb, user, (const char *)password);
    mbedtls_platform_zeroize(password, sizeof(password));
    if (!rc) rc = vnc_action(&rfb, args, &frame);
out:
    mbedtls_platform_zeroize(password, sizeof(password));
    if (conn.via_ssh) snag_child_free(&conn.ssh);
    if (conn.multi && conn.dial) (void)curl_multi_remove_handle(conn.multi, conn.dial);
    if (conn.dial) curl_easy_cleanup(conn.dial);
    if (conn.multi) curl_multi_cleanup(conn.multi);
    if (!rc) {
        rc = vnc_result(session, snag_json_string(args, "action"), &rfb, &frame,
            message, sizeof(message), result);
    } else if (conn.error || rfb.error) {
        snprintf(message, sizeof(message), "%s", conn.error ? conn.error : rfb.error);
    }
    if (!*result) *result = snag_tool_result_terminal(rc == 0, message);
    snag_buf_free(&frame);
    return !*result ? -1 : conn.interrupted == 2 ? 2 : 0;
}
#else
int
snag_vnc(const struct snag_response_item *call, const struct snag_config *config,
    struct snag_session *session, snag_tool_pump_fn pump, void *opaque, snag_wake_fd wake,
    json_t **result)
{
    (void)call;
    (void)config;
    (void)session;
    (void)pump;
    (void)opaque;
    (void)wake;
    *result = snag_tool_result_terminal(false, "VNC is unavailable in this build");
    return *result ? 0 : -1;
}
#endif /* SNAJPAGENT_VNC */
