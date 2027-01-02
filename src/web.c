/* SPDX-License-Identifier: GPL-2.0-only */
#include "web.h"
#include "app.h"
#include "base.h"
#include "fs.h"
#include "store_internal.h"
#include "session_host.h"
#include "cli.h"
#include "json.h"
#include "net.h"
#include "tls.h"
#include "term_host.h"
#include "vm_terminal.h"
#include "wake.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if SNAJPAGENT_VM && !defined(_WIN32)
#include <limits.h>
#include <signal.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/un.h>
#include "web_audio.h"
#include <unistd.h>

static const unsigned char page[] = {
#include "../build/web.html.inc"
};
static const unsigned char script[] = {
#include "../build/web.js.inc"
};

/* One streaming display plus short requests. A speculative browser socket
 * must never block input or drain the process's descriptor table. */
#define WEB_CLIENTS 8u
#define WEB_FDS (WEB_CLIENTS + 3u)
#define WEB_HEADERS 16384u
#define WEB_BODY (SNAG_MAX_DIRECT_PROMPT + 12u) /* Bracketed paste delimiters. */

struct client {
    int fd;
    struct snag_tls *tls;
    struct snag_buf in, out;
    size_t body, length, sent;
    bool input;
    uint64_t deadline;
};

/* Only the current display has the one-use return key. Prove the server
 * identity to that tab before it sends its key to a reused loopback port. */
struct web_return {
    char tag[SNAG_ID_HEX_LEN + 1u], proof[SNAG_ID_HEX_LEN + 1u];
    char digest[SNAG_SHA256_HEX_LEN + 1u];
};

struct snag_web {
    struct snag_web_endpoint endpoint;
    struct snag_tls_config *tls;
    struct web_return ticket;
    const char *const *argv;
    int channel;
    struct snag_vm_terminal *terminal;
    struct snag_vm_grid grid;
    struct snag_buf input;
    int listener, devices, audio;
    char device[SNAG_ID_HEX_LEN + 1u], directory[80], stream[32];
    unsigned char audio_mode, pcm[SNAG_WEB_BLOCK];
    struct client *callback;
    size_t sent, received;
    size_t rows, columns;
    char link[48u + 2u + SNAG_ID_HEX_LEN];
    struct client slots[WEB_CLIENTS], *display;
    char origin[48], bearer[8u + SNAG_ID_HEX_LEN], view[32];
    unsigned long generation;
    size_t offset;
    uint64_t paint_at, paint_by;
    bool vim, dirty, full;
};

static volatile sig_atomic_t stopped;
static snag_wake_fd wake[2] = {SNAG_WAKE_INVALID, SNAG_WAKE_INVALID};

static void
stop(int sig)
{
    stopped = sig;
    snag_wakeup_send(wake[1]);
}

static int empty(struct client *, const char *);
static int reply(struct client *, const char *, const char *, const void *, size_t);
#include "web_audio.inc"

static void
drop(struct snag_web *s, struct client *c)
{
    if (s->display == c) {
        s->display = NULL;
        web_audio_stop(s);
    }
    if (s->callback == c) web_audio_stop(s);
    snag_tls_close(c->tls);
    if (c->fd >= 0) (void)snag_socket_close(c->fd);
    snag_buf_free(&c->in);
    snag_buf_free(&c->out);
    *c = (struct client){.fd = -1};
}

/* A row is a list of styled UTF-8 runs. Preserve cell widths independently
 * of the browser's fallback fonts. Blank rows still clear old content. */
static int
row_update(struct snag_vm_grid *grid, size_t row, struct snag_buf *out)
{
    const struct snag_vm_cell *line = grid->back.cells + row * grid->columns;
    if (snag_buf_printf(out, ",[%zu", row) < 0) return -1;
    struct snag_buf run = {.max = SIZE_MAX};
    int rc = -1;
    size_t end = grid->columns;
    while (end && !line[end - 1u].length && !line[end - 1u].continuation &&
        !line[end - 1u].background && !(line[end - 1u].style & ~SNAG_VM_NATIVE)) --end;
    for (size_t column = 0u; column < end;) {
        const struct snag_vm_cell *first = line + column;
        size_t start = column;
        snag_buf_reset(&run);
        do {
            const struct snag_vm_cell *cell = line + column;
            if (cell->length) {
                if (snag_buf_append(&run, grid->back.text.data + cell->offset,
                    cell->length) < 0) goto done;
            } else if (snag_buf_putc(&run, ' ') < 0) goto done;
            column += cell->width ? cell->width : 1u;
            if (cell->width > 1u || cell->length > 1u) break;
        } while (column < end && line[column].style == first->style &&
            line[column].foreground == first->foreground &&
            line[column].background == first->background && line[column].width <= 1u &&
            line[column].length <= 1u);
        uint32_t fg = first->foreground, bg = first->background;
        if (!(first->style & SNAG_VM_NATIVE) && grid->color) {
            fg = (first->style >> 4u) & 15u;
            bg = (first->style >> 9u) & 15u;
        }
        if (snag_buf_printf(out, ",%zu,%u,%u,%u,", column - start, first->style, fg, bg) < 0 ||
            snag_json_append_string(out, (char *)run.data, run.len) < 0) goto done;
    }
    rc = snag_buf_putc(out, ']');
done:
    snag_buf_free(&run);
    return rc;
}

/* A prompt erase, transcript append and new prompt can arrive in separate
 * PTY reads. Allow a short gap between reads, capped at one 60 Hz frame
 * under continuous output. Input and audio keep their ordinary poll cadence. */
void
snag_grid_pty_output(uint64_t *at, uint64_t *by)
{
    uint64_t now = snag_monotonic_ms();
    if (!*by) *by = now + 16u;
    *at = now + 4u;
    if (*at > *by) *at = *by;
}

void
snag_web_pty_output(struct snag_web *s)
{
    if (s && s->display) snag_grid_pty_output(&s->paint_at, &s->paint_by);
}

bool
snag_web_settling(const struct snag_web *s)
{
    return s && s->display && s->paint_at && snag_monotonic_ms() < s->paint_at;
}

/* A browser-only workspace can keep the published grid as its delta base
 * until the stream drains. A mirror must still flush its local terminal. */
bool
snag_web_defer(struct snag_web *s)
{
    if (!s || !s->display || !s->display->out.len) return false;
    s->dirty = true;
    return true;
}

int
snag_grid_frame(struct snag_buf *out, struct snag_vm_grid *grid, const struct snag_buf *panes,
    size_t row, size_t column, bool visible, bool mouse, bool full, size_t *header)
{
    if (snag_buf_printf(out, "[%zu,%zu,%d,%d,%d", grid->rows, grid->columns,
        visible ? (int)row : -1, visible ? (int)column : -1,
        mouse ? 1 : 0) < 0) return -1;
    if (snag_buf_putc(out, ',') < 0 || snag_json_append_string(out,
        panes ? (char *)panes->data : "", panes ? panes->len : 0u) < 0) return -1;
    if (header) *header = out->len;
    for (size_t i = 0u; i < grid->rows; ++i) {
        if ((full || snag_vm_grid_row_changed(grid, i)) && row_update(grid, i, out) < 0)
            return -1;
    }
    return snag_buf_putc(out, ']');
}

int
snag_web_frame(struct snag_web *s, struct snag_vm_grid *grid, const struct snag_buf *panes,
    size_t row, size_t column, bool visible, bool mouse)
{
    if (!s || !s->display) return 0;
    struct snag_buf *out = &s->display->out;
    if (out->len || (s->vim && snag_web_settling(s))) {
        s->full = true;
        return 0;
    }
    if (snag_grid_frame(out, grid, panes, row, column, visible, mouse, s->full, NULL) < 0 ||
        snag_buf_putc(out, '\n') < 0) return -1;
    s->paint_at = s->paint_by = 0u;
    s->dirty = s->full = false;
    return 1;
}

static int
paint(struct snag_web *s)
{
    struct snag_vm_grid *grid = &s->grid;
    struct snag_vm_rectangle rect = {.rows = (unsigned int)grid->rows,
        .columns = (unsigned int)grid->columns};
    size_t row = SIZE_MAX, column = SIZE_MAX;
    snag_vm_grid_begin(grid);
    if (snag_vm_terminal_draw(s->terminal, grid, &rect, s->offset, &row, &column) < 0)
        return -1;
    bool visible = row < grid->rows && column < grid->columns;
    if (snag_web_frame(s, grid, NULL, row, column, visible,
        snag_vm_terminal_mouse(s->terminal)) < 0) return -1;
    snag_vm_grid_commit(grid, row, column, visible);
    return 0;
}

static const char headers[] =
    "Cache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n"
    "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; "
    "img-src data:; connect-src 'self'; "
    "frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n"
    "Referrer-Policy: no-referrer\r\nCross-Origin-Resource-Policy: same-origin\r\n";

static int
reply(struct client *c, const char *status, const char *type, const void *bytes, size_t length)
{
    if (snag_buf_printf(&c->out, "HTTP/1.1 %s\r\n%sContent-Type: %s\r\n"
        "Content-Length: %zu\r\n\r\n", status, headers, type, length) < 0) return -1;
    return length ? snag_buf_append(&c->out, bytes, length) : 0;
}

static int
empty(struct client *c, const char *status)
{
    return reply(c, status, "text/plain", NULL, 0u);
}

static bool
number(const char *text, size_t max, size_t *value)
{
    if (!*text) return false;
    *value = 0u;
    while (*text) {
        unsigned int digit = (unsigned int)(*text++ - '0');
        if (digit > 9u || digit > max || *value > (max - digit) / 10u) return false;
        *value = *value * 10u + digit;
    }
    return true;
}

/* One private, atomic preference per session or workspace. Neither the
 * launch token nor the tab's return key belongs in durable state. */
#define WEB_STATE "web.resume"

static struct snag_web_endpoint
load_listener(int dir, struct web_return *ticket, bool *secure)
{
    const struct snag_web_endpoint invalid = {.port = -1};
    if (dir < 0) return invalid;
    int fd = snag_open_read_security_at(dir, WEB_STATE, false);
    if (fd < 0) return invalid;
    char data[176];
    ssize_t n = snag_store_verify_private_fd(fd, false, WEB_STATE, NULL, 0u) < 0 ?
        -1 : read(fd, data, sizeof(data));
    (void)close(fd);
    if (n <= 0 || (size_t)n >= sizeof(data) || memchr(data, 0, (size_t)n)) return invalid;
    data[n] = '\0';
    char *fields = strchr(data, '\n');
    if (!fields) return invalid;
    *fields++ = '\0';
    if (!strncmp(fields, "tls:", 4u)) {
        if (secure) *secure = true;
        fields += 4u;
    }
    struct snag_web_endpoint endpoint = snag_cli_web_endpoint(data);
    if (endpoint.port <= 0) return invalid;
    if (ticket && snag_hex_is_lower(fields, 2u * SNAG_ID_HEX_LEN + SNAG_SHA256_HEX_LEN)) {
        memcpy(ticket->tag, fields, SNAG_ID_HEX_LEN);
        memcpy(ticket->proof, fields + SNAG_ID_HEX_LEN, SNAG_ID_HEX_LEN);
        memcpy(ticket->digest, fields + 2u * SNAG_ID_HEX_LEN, SNAG_SHA256_HEX_LEN);
    }
    return endpoint;
}

int
snag_web_save(const struct snag_web *s, int dir)
{
    if (!s) return snag_unlink_at(dir, WEB_STATE, false) < 0 && errno != ENOENT ? -1 : 0;
    char data[176], temp[SNAG_ID_HEX_LEN + 1u], listen[SNAG_WEB_ENDPOINT_SIZE];
    const struct web_return *t = &s->ticket;
    if (s->endpoint.address) snag_cli_web_format(s->endpoint, listen);
    else (void)snprintf(listen, sizeof(listen), "%d", s->endpoint.port);
    int n = snprintf(data, sizeof(data), "%s\n%s%s%s%s", listen,
        s->tls ? "tls:" : "", t->tag, t->proof, t->digest);
    if (n < 0 || (size_t)n >= sizeof(data) || snag_random_id(temp) < 0) return -1;
    int fd = snag_create_private_at(dir, temp, true);
    if (fd < 0) return -1;
    int rc = snag_write_full(fd, data, (size_t)n);
    if (close(fd) < 0) rc = -1;
    if (!rc) rc = snag_rename_at(dir, temp, dir, WEB_STATE);
    if (rc < 0) (void)snag_unlink_at(dir, temp, false);
    return rc;
}

/* Opening a display (including from a fresh link) replaces the old ticket
 * and supersedes the old tab's input lease. Resizing does neither. */
static int
open_display(struct snag_web *s, struct client *c, char *body, bool open)
{
    char *space = strchr(body, ' ');
    if (!space) return empty(c, "400 Bad Request");
    *space++ = '\0';
    size_t rows, columns;
    if (!number(body, USHRT_MAX, &rows) || !number(space, USHRT_MAX, &columns) ||
        !rows || !columns || rows > SNAG_MEMORY_LIMIT / (2u * sizeof(struct snag_vm_cell)) /
        columns) return empty(c, "400 Bad Request");
    if (s->vim) {
        s->rows = rows;
        s->columns = columns;
        s->full = true;
    } else {
        if (snag_vm_grid_resize(&s->grid, rows, columns) < 0) return -1;
        if (!s->terminal) {
            s->terminal = snag_vm_terminal_command(s->argv, s->channel, s->device,
                (unsigned int)rows, (unsigned int)columns);
            if (!s->terminal) return -1;
        } else if (snag_vm_terminal_resize(s->terminal, (unsigned int)rows,
            (unsigned int)columns) < 0) return -1;
        s->offset = 0u;
        s->dirty = true;
    }
    if (!open) return empty(c, "200 OK");
    struct web_return next;
    char key[SNAG_ID_HEX_LEN + 1u];
    if (snag_random_id(next.tag) < 0 || snag_random_id(next.proof) < 0 ||
        snag_random_id(key) < 0) return -1;
    snag_sha256_hex(key, SNAG_ID_HEX_LEN, next.digest);
    s->ticket = next;
    if (s->display) drop(s, s->display);
    s->display = c;
    s->grid.valid = false;
    (void)snprintf(s->view, sizeof(s->view), "%lu", ++s->generation);
    return snag_buf_printf(&c->out, "HTTP/1.1 200 OK\r\n%sContent-Type: application/x-ndjson\r\n"
        "X-View: %s\r\nX-Vim: %d\r\nX-Return: %s%s%s\r\nX-Terminal: %s\r\n\r\n",
        headers, s->view, s->vim ? 1 : 0, next.tag, next.proof, key, s->bearer + 7u);
}

static int
dispatch(struct snag_web *s, struct client *c, const char *request, const char *view,
    const char *audio)
{
    char *body = (char *)c->in.data + c->body;
    if (!strcmp(request, "POST /open HTTP/1.1"))
        return open_display(s, c, body, true);
    if (!s->display || !view || strcmp(view, s->view)) return empty(c, "409 Conflict");
    if (!strcmp(request, "POST /audio HTTP/1.1")) return web_audio_request(s, c, audio);
    if (!strcmp(request, "POST /size HTTP/1.1")) return open_display(s, c, body, false);
    if (!strcmp(request, "POST /scroll HTTP/1.1")) {
        if (s->vim) return empty(c, "200 OK");
        /* A single delta is the original wire format. Apply a burst in
         * order, but publish only after validating the entire request. */
        size_t rows = snag_vm_terminal_history_rows(s->terminal);
        size_t offset = s->offset < rows ? s->offset : rows;
        for (size_t step = 0u; ; ++step) {
            char *next = strchr(body, ',');
            if (next) *next++ = '\0';
            size_t n;
            if (step >= 256u || !number(body + (*body == '-'), USHRT_MAX, &n))
                return empty(c, "400 Bad Request");
            if (*body == '-') offset -= n < offset ? n : offset;
            else offset += n < rows - offset ? n : rows - offset;
            if (!next) break;
            body = next;
        }
        if (s->offset != offset) {
            s->offset = offset;
            s->dirty = true;
        }
    } else if (!strcmp(request, "POST /input HTTP/1.1")) {
        if (s->vim) {
            if (s->input.len) return empty(c, "409 Input pending");
            if (snag_buf_append(&s->input, body, c->length) < 0) return -1;
            c->input = true;
            return empty(c, "200 OK");
        }
        if (snag_vm_terminal_writing(s->terminal)) return empty(c, "409 Input pending");
        c->input = true;
        struct snag_vm_input_event event = {.kind = SNAG_VM_RAW,
            .wire = (const unsigned char *)body, .wire_length = c->length};
        if (snag_vm_terminal_input(s->terminal, &event) < 0) return -1;
        if (s->offset) s->dirty = true;
        s->offset = 0u;
    } else return empty(c, "404 Not Found");
    return empty(c, "200 OK");
}

/* One fixed-length request per socket. Never forward a request, reuse an
 * ambiguous connection, expose files or interpret terminal text as HTML. */
static int
parse(struct snag_web *s, struct client *c)
{
    if (snag_buf_terminate(&c->in) < 0) return -1;
    if (c->body && c->in.len < c->body + c->length) return 0;
    const char *data = (char *)c->in.data;
    const char *separator = strstr(data, "\r\n\r\n");
    if (!separator) return c->in.len > WEB_HEADERS ? empty(c, "431 Headers Too Large") : 0;
    c->body = (size_t)(separator - data) + 4u;
    if (c->body > WEB_HEADERS) return empty(c, "431 Headers Too Large");
    char start[WEB_HEADERS + 1u];
    memcpy(start, data, c->body);
    start[c->body] = '\0';
    char *end = start + c->body - 4u;
    const char *host = NULL, *origin = NULL, *auth = NULL, *length = NULL, *view = NULL;
    const char *audio = NULL;
    char *line = strstr(start, "\r\n");
    *line = '\0';
    while (line < end) {
        char *key = line + 2u;
        line = strstr(key, "\r\n");
        if (!line) return empty(c, "400 Bad Request");
        *line = '\0';
        char *value = strchr(key, ':');
        if (!value) return empty(c, "400 Bad Request");
        *value++ = '\0';
        while (*value == ' ' || *value == '\t') ++value;
        const char **slot;
        if (!strcasecmp(key, "Host")) slot = &host;
        else if (!strcasecmp(key, "Origin")) slot = &origin;
        else if (!strcasecmp(key, "Authorization")) slot = &auth;
        else if (!strcasecmp(key, "Content-Length")) slot = &length;
        else if (!strcasecmp(key, "X-Audio")) slot = &audio;
        else if (!strcasecmp(key, "X-View")) slot = &view;
        else if (!strcasecmp(key, "Transfer-Encoding")) return empty(c, "400 Bad Request");
        else continue;
        if (*slot) return empty(c, "400 Bad Request");
        *slot = value;
    }
    if (!host || strcmp(host, s->origin + (s->tls ? 8u : 7u))) return empty(c, "403 Forbidden");
    if (!strcmp(start, "GET / HTTP/1.1"))
        return reply(c, "200 OK", "text/html; charset=utf-8", page, sizeof(page));
    if (!strcmp(start, "GET /terminal.js HTTP/1.1"))
        return reply(c, "200 OK", "text/javascript; charset=utf-8", script, sizeof(script));
    if (strncmp(start, "POST ", 5u)) return empty(c, "404 Not Found");
    if (!origin || strcmp(origin, s->origin) || !auth) return empty(c, "403 Forbidden");
    bool probe = !strcmp(start, "POST /probe HTTP/1.1");
    bool resume = !strcmp(start, "POST /resume HTTP/1.1");
    if (probe || resume) {
        if (s->generation || !s->ticket.tag[0] || strncmp(auth, "Bearer ", 7u) ||
            !snag_hex_is_lower(auth + 7u, SNAG_ID_HEX_LEN)) return empty(c, "403 Forbidden");
        if (probe) {
            if (strcmp(auth + 7u, s->ticket.tag)) return empty(c, "403 Forbidden");
        } else {
            char digest[SNAG_SHA256_HEX_LEN + 1u];
            snag_sha256_hex(auth + 7u, SNAG_ID_HEX_LEN, digest);
            if (strcmp(digest, s->ticket.digest)) return empty(c, "403 Forbidden");
        }
    } else if (strcmp(auth, s->bearer)) return empty(c, "403 Forbidden");
    if (!length || !number(length, WEB_BODY, &c->length)) return empty(c, "400 Bad Request");
    if (c->in.len < c->body + c->length) return 0;
    if (c->in.len != c->body + c->length) return empty(c, "400 Bad Request");
    if (strcmp(start, "POST /input HTTP/1.1") && strcmp(start, "POST /audio HTTP/1.1") &&
        memchr(data + c->body, 0, c->length))
        return empty(c, "400 Bad Request");
    if (probe) return reply(c, "200 OK", "text/plain", s->ticket.proof, SNAG_ID_HEX_LEN);
    return dispatch(s, c, resume ? "POST /open HTTP/1.1" : start, view, audio);
}

static int
service(struct snag_web *s, struct client *c, short events)
{
    if (events & (POLLERR | POLLHUP | POLLNVAL)) {
        drop(s, c);
        return 0;
    }
    if (events & POLLOUT) {
        const unsigned char *data = c->out.data + c->sent;
        size_t length = c->out.len - c->sent;
        ssize_t n = c->tls ? snag_tls_write(c->tls, data, length) :
            snag_socket_send(c->fd, data, length);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        if (n > 0) {
            c->sent += (size_t)n;
            if (c->sent < c->out.len) return 0;
            if (c == s->display) {
                snag_buf_reset(&c->out);
                c->sent = 0u;
                return 0;
            }
        }
        drop(s, c);
    } else if (events & POLLIN) {
        unsigned char bytes[16384];
        ssize_t n = c->tls ? snag_tls_read(c->tls, bytes, sizeof(bytes)) :
            snag_socket_recv(c->fd, bytes, sizeof(bytes));
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        if (n <= 0 || c == s->display || c == s->callback ||
            snag_buf_append(&c->in, bytes, (size_t)n) < 0)
            drop(s, c);
        else return parse(s, c);
    }
    return 0;
}

static void
admit(struct snag_web *s, int listener)
{
    int fd = snag_socket_accept(listener);
    if (fd < 0) return;
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) {
        struct client *c = s->slots + i;
        if (c->fd >= 0) continue;
        c->fd = fd;
        if (s->tls && !(c->tls = snag_tls_open(s->tls, fd, NULL))) {
            drop(s, c);
            return;
        }
        snag_socket_nodelay(fd);
        c->deadline = snag_monotonic_ms() + 10000u;
        snag_buf_init(&c->in, WEB_HEADERS + WEB_BODY + 1u);
        snag_buf_init(&c->out, SIZE_MAX);
        return;
    }
    (void)snag_socket_close(fd);
}

size_t
snag_web_poll(struct snag_web *s, struct pollfd *fds, int *timeout)
{
    if (!s) return 0u;
    if (!fds) return WEB_FDS;
    bool writing = snag_vm_terminal_writing(s->terminal);
    bool done = s->terminal && snag_vm_terminal_fd(s->terminal) < 0;
    fds[0] = (struct pollfd){.fd = s->listener, .events = POLLIN};
    uint64_t now = snag_monotonic_ms();
    if (s->paint_at && s->display && !s->display->out.len) {
        int wait = s->paint_at > now ? (int)(s->paint_at - now) : 0;
        if (*timeout < 0 || wait < *timeout) *timeout = wait;
    }
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) {
        struct client *c = s->slots + i;
        if (c->fd >= 0 && (c != s->display || done)) {
            if (now >= c->deadline) drop(s, c);
            else if (*timeout < 0 || c->deadline - now < (uint64_t)*timeout)
                *timeout = (int)(c->deadline - now);
        }
        short events = c->input && writing ? 0 : c->out.len ? POLLOUT : POLLIN;
        if (c->tls) events = snag_tls_poll(c->tls, events, timeout);
        fds[i + 1u] = (struct pollfd){.fd = c->fd, .events = events};
    }
    fds[WEB_FDS - 2u] = (struct pollfd){.fd = s->devices, .events = POLLIN};
    fds[WEB_FDS - 1u] = (struct pollfd){.fd = s->audio, .events = POLLIN |
        (s->callback && s->sent < SNAG_WEB_BLOCK ? POLLOUT : 0)};
    return WEB_FDS;
}

int
snag_web_step(struct snag_web *s, const struct pollfd *fds, struct snag_buf *input)
{
    if (!s) return 0;
    if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return snag_errno(EIO);
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) {
        struct client *c = s->slots + i;
        if (c->fd < 0) continue;
        short events = fds[i + 1u].revents;
        if (c->tls) events = snag_tls_step(c->tls, events);
        if (!events) continue;
        if (service(s, c, events) < 0) {
            if (!s->vim) return -1;
            drop(s, c);
        } else if (s->vim && c->input && (events & POLLIN)) {
            /* :web off and :qa may close the listener in this turn. */
            (void)service(s, c, POLLOUT);
        }
    }
    if (s->audio >= 0 && fds[WEB_FDS - 1u].revents &&
        web_audio_io(s, fds[WEB_FDS - 1u].revents) < 0) web_audio_stop(s);
    if (fds[WEB_FDS - 2u].revents & POLLIN) {
        int fd = snag_socket_accept(s->devices);
        if (fd >= 0) {
#ifdef __ANDROID__
            if (snag_session_peer_verify(fd) != 1) {
                (void)snag_socket_close(fd);
                fd = -1;
            }
#endif
            if (fd < 0 || s->audio >= 0 || !s->display) {
                if (fd >= 0) (void)snag_socket_close(fd);
            } else s->audio = fd;
        }
    }
    if (fds[0].revents & POLLIN) admit(s, s->listener);
    if (input && s->input.len) {
        *input = s->input;
        s->input = (struct snag_buf){.max = WEB_BODY};
    }
    return s->display && !s->display->out.len && (s->dirty || s->full || s->paint_at) &&
        !snag_web_settling(s);
}

static int
serve(struct snag_web *s)
{
    while (!stopped && (!s->vim || !s->display)) {
        int pty = snag_vm_terminal_fd(s->terminal);
        bool done = s->terminal && pty < 0;
        if (!s->vim && s->display && !s->display->out.len && s->dirty &&
            (done || !snag_web_settling(s)) && paint(s) < 0)
            return -1;
        if (done && (!s->display || !s->display->out.len)) return 0;
        struct pollfd fds[2u + WEB_FDS] = {
            {.fd = pty, .events = POLLIN | (snag_vm_terminal_writing(s->terminal) ? POLLOUT : 0)},
            {.fd = wake[0], .events = POLLIN}};
        int timeout = -1;
        (void)snag_web_poll(s, fds + 2u, &timeout);
        if (done && !s->display) return 0;
        if (poll(fds, WEB_FDS + 2u, timeout) < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (stopped) break;
        if (fds[0].revents) {
            int changed = snag_vm_terminal_step(s->terminal);
            if (changed < 0) return -1;
            if (changed) {
                s->dirty = true;
                snag_web_pty_output(s);
            }
            if (s->offset > snag_vm_terminal_history_rows(s->terminal)) s->offset = 0u;
            if (snag_vm_terminal_fd(s->terminal) < 0 && s->display)
                s->display->deadline = snag_monotonic_ms() + 2000u;
        }
        if (snag_web_step(s, fds + 2u, NULL) < 0) return -1;
    }
    return 0;
}

void
snag_web_close(struct snag_web *s)
{
    if (!s) return;
    web_audio_close(s);
    (void)snag_socket_close(s->listener);
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) drop(s, s->slots + i);
    snag_tls_config_free(s->tls);
    snag_buf_free(&s->input);
    snag_vm_grid_free(&s->grid);
    free(s);
}

struct snag_web *
snag_web_open(struct snag_web_endpoint *endpoint, int directory, const struct snag_config *config)
{
    struct snag_web *s = calloc(1u, sizeof(*s));
    if (!s) return NULL;
    bool secure = false;
    struct snag_web_endpoint previous = load_listener(directory, &s->ticket, &secure);
    if (config->tls_certificate) s->tls = snag_tls_config(config, true);
    if ((config->tls_certificate || secure) && !s->tls) {
        free(s);
        if (!config->tls_certificate) errno = EACCES;
        return NULL;
    }
    s->devices = s->audio = -1;
    s->vim = true;
    s->input.max = WEB_BODY;
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) s->slots[i].fd = -1;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr =
        endpoint->address ? endpoint->address : htonl(INADDR_LOOPBACK)};
    address.sin_port = htons((uint16_t)endpoint->port);
    socklen_t length = sizeof(address);
    memcpy(s->bearer, "Bearer ", 7u);
    int fd = s->listener = snag_socket_open(AF_INET, SOCK_STREAM, 0);
    int reuse = 1;
    if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0 ||
        snag_random_id(s->bearer + 7u) < 0 || web_audio_listen(s) < 0 ||
        snag_socket_bind(fd, (struct sockaddr *)&address, length) < 0 ||
        snag_socket_listen(fd, WEB_CLIENTS) < 0 ||
        getsockname(fd, (struct sockaddr *)&address, &length) < 0) {
        int saved = errno;
        snag_web_close(s);
        errno = saved;
        return NULL;
    }
    s->endpoint = *endpoint;
    s->endpoint.port = ntohs(address.sin_port);
    if (!endpoint->port || previous.port != s->endpoint.port ||
        previous.address != endpoint->address || secure != !!s->tls)
        memset(&s->ticket, 0, sizeof(s->ticket));
    *endpoint = s->endpoint;
    char listen[SNAG_WEB_ENDPOINT_SIZE];
    snag_cli_web_format(*endpoint, listen);
    (void)snprintf(s->origin, sizeof(s->origin), "%s://%s",
        s->tls ? "https" : "http", listen);
    (void)snprintf(s->link, sizeof(s->link), "%s/#%s", s->origin, s->bearer + 7u);
    return s;
}

const char *
snag_web_audio(const struct snag_web *s)
{
    return s->device;
}

const char *
snag_web_link(const struct snag_web *s)
{
    return s->link;
}

bool
snag_web_connected(const struct snag_web *s)
{
    return s && s->display;
}

/* Zero opens the current tab's size picker. Keep this out of grid text:
 * a transcript or terminal escape sequence must never change preferences. */
int
snag_web_font(struct snag_web *s, unsigned int size)
{
    return snag_buf_printf(&s->display->out, "{\"fontsize\":%u}\n", size);
}

void
snag_web_size(const struct snag_web *s, size_t *rows, size_t *columns)
{
    *rows = s->rows;
    *columns = s->columns;
}

int
snag_web_wait(struct snag_web *s, int *signal_number)
{
    stopped = 0;
    struct snag_shutdown shutdown = {0};
    int rc = -1;
    if (snag_wakeup_create(wake) < 0 || snag_shutdown_install(&shutdown, stop, true) < 0)
        goto out;
    if (printf("Open this private terminal link in your browser (Ctrl-C to stop):\n%s\n",
            s->link) < 0 || fflush(stdout) < 0) goto out;
    /* Vim takes over the listener once the browser supplies a viewport. */
    if (!serve(s)) rc = stopped ? 0 : 1;
out:
    *signal_number = stopped;
    snag_shutdown_finish(&shutdown);
    snag_wakeup_close(wake);
    return rc;
}

static int
finish(struct snag_vm_terminal *terminal)
{
    if (!terminal) return 0;
    if (snag_vm_terminal_fd(terminal) >= 0) snag_vm_terminal_stop(terminal);
    /* Allow the terminal client to detach and report its final session. A hung child
     * is killed and joined by the terminal destructor after this grace. */
    uint64_t until = snag_monotonic_ms() + 5000u;
    while (snag_vm_terminal_status(terminal) < 0 && snag_monotonic_ms() < until) {
        struct pollfd pty = {.fd = snag_vm_terminal_fd(terminal), .events = POLLIN};
        (void)poll(&pty, 1u, 20);
        if (snag_vm_terminal_step(terminal) < 0) break;
    }
    int status = snag_vm_terminal_status(terminal);
    snag_vm_terminal_free(terminal);
    return status < 0 ? 1 : status;
}

/* The owner reports its initial ID and the terminal client reports any
 * committed switch on exit. Never infer the session from screen text or --last. */
static void
finish_session(int fd, const char *program, const struct snag_cli *cli, const struct snag_web *s,
    bool interrupted, const char *selected)
{
    struct snag_session_packet packet = {0};
    char id[SNAG_ID_HEX_LEN + 1u] = "";
    while (snag_session_packet_read(fd, &packet) == 1) {
        if (!snag_session_ready_id(&packet, id)) return;
        packet.used = 0u;
    }
    /* Before a viewport arrives there is no PTY and hence no owner report.
     * Only an explicitly resolved existing session is a valid resume target. */
    if (!id[0] && interrupted && !s->generation && selected)
        memcpy(id, selected, sizeof(id));
    if (!id[0]) return;
    char *dotdir = snag_app_dotdir(cli->dotdir, NULL, 0u);
    if (!dotdir) return;
    struct snag_store store;
    struct snag_session target;
    snag_store_init(&store);
    snag_session_init(&target);
    if (snag_store_open(&store, dotdir, NULL, 0u) < 0 ||
        snag_store_open_session_directory(&store, &target, id, NULL, 0u) < 0 ||
        snag_web_save(s, target.dir_fd) < 0)
        (void)fprintf(stderr, "snajpagent: cannot save web listener for %s\n", id);
    snag_session_close(&target);
    snag_store_close(&store);
    if (!interrupted) {
        free(dotdir);
        return;
    }
    enum snag_color_mode color = snag_cli_color(cli, SNAG_COLOR_AUTO);
    if (!cli->color) {
        struct snag_config config;
        snag_config_init(&config);
        if (!snag_config_load(&config, cli->config_path, dotdir, NULL, 0u)) color = config.color;
        snag_config_free(&config);
    }
    snag_app_print_resume(program, dotdir, id, false, color, true);
    free(dotdir);
}

int
snag_web_run(const char *program, int argc, char **argv, const struct snag_cli *cli)
{
    char *id = NULL, error[256] = "";
    int directory = -1;
    /* A browser-only picker cannot choose a target before its display exists. */
    if ((cli->resume || cli->attach) && (!cli->web || cli->resume_id || cli->attach_id ||
            cli->last || cli->session_name) &&
        snag_app_select_session(cli, &id, NULL, &directory, error, sizeof(error)) < 0) {
        (void)fprintf(stderr, "%s: %s\n", program, error[0] ? error : strerror(errno));
        return 3;
    }
    struct snag_web_endpoint endpoint = snag_cli_web_choice(
        load_listener(directory, NULL, NULL), cli->web != NULL, cli->no_web, cli->web_listen);
    if (endpoint.port < 0) {
        struct snag_cli selected = *cli;
        snag_cli_select(&selected, id);
        int result = snag_app_run(&selected, program, -1);
        if (!result && cli->no_web && snag_web_save(NULL, directory) < 0)
            (void)fprintf(stderr, "snajpagent: cannot clear web preference\n");
        if (directory >= 0) (void)close(directory);
        free(id);
        return result;
    }
    struct snag_config config;
    snag_config_init(&config);
    char *dotdir = snag_app_dotdir(cli->dotdir, error, sizeof(error));
    struct snag_web *s = NULL;
    if (dotdir && !snag_config_load(&config, cli->config_path, dotdir, error, sizeof(error)))
        s = snag_web_open(&endpoint, directory, &config);
    int saved = errno;
    free(dotdir);
    snag_config_free(&config);
    if (directory >= 0) (void)close(directory);
    if (!s) {
        (void)fprintf(stderr,
            "snajpagent: web server: %s; check [tls] or use -w 0 or --no-web\n",
            *error ? error : strerror(saved));
        free(id);
        return 1;
    }
    char *path = snag_program_path(program);
    const char **command = calloc((size_t)argc + 5u, sizeof(*command));
    int pair[2] = {-1, -1}, signal_number = 0, rc = -1;
    char descriptor[32];
    if (!path || !command || snag_session_stream_pair(pair) < 0) goto out;
    s->channel = pair[1];
    (void)snprintf(descriptor, sizeof(descriptor), "%d", s->channel);
    size_t count = 0u;
    command[count++] = path;
    command[count++] = "--internal-web-frontend";
    command[count++] = descriptor;
    command[count++] = id ? id : "";
    for (int i = 0; i < argc; ++i) {
        if (argv[i] != cli->web && argv[i] != cli->web_listen) command[count++] = argv[i];
    }
    s->argv = command;
    s->vim = false;
    rc = snag_web_wait(s, &signal_number);
out:
    if (rc < 0) (void)fprintf(stderr, "snajpagent: web terminal: %s\n", strerror(errno));
    if (pair[1] >= 0) (void)close(pair[1]);
    int status = finish(s->terminal);
    if (rc >= 0) finish_session(pair[0], path, cli, s, signal_number == SIGINT, id);
    if (signal_number == SIGINT && status == 128 + SIGTERM) status = 0;
    snag_web_close(s);
    free(id);
    if (pair[0] >= 0) (void)close(pair[0]);
    free(command);
    free(path);
    return rc < 0 ? 1 : status;
}
#else
int
snag_web_run(const char *program, int argc, char **argv, const struct snag_cli *cli)
{
    if (!cli->web) return snag_app_run(cli, program, -1);
    (void)argc;
    (void)argv;
    (void)cli;
    (void)fprintf(stderr, "snajpagent: --web requires a POSIX build with Vim support\n");
    return 2;
}
#endif
