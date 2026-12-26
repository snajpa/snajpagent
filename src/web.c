/* SPDX-License-Identifier: GPL-2.0-only */
#include "web.h"
#include "base.h"
#include "json.h"
#include "net.h"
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
#define WEB_HEADERS 16384u
#define WEB_BODY (SNAG_MAX_DIRECT_PROMPT + 12u) /* Bracketed paste delimiters. */

struct client {
    int fd;
    struct snag_buf in, out;
    size_t body, length, sent;
    bool input;
    uint64_t deadline;
};

struct server {
    const char *const *argv;
    struct snag_vm_terminal *terminal;
    struct snag_vm_grid grid;
    struct snag_buf panes;
    struct client slots[WEB_CLIENTS], *display;
    char origin[48], bearer[8u + SNAG_ID_HEX_LEN], view[32];
    unsigned long generation;
    size_t offset;
    bool vim, dirty;
};

static volatile sig_atomic_t stopped;
static snag_wake_fd wake[2] = {SNAG_WAKE_INVALID, SNAG_WAKE_INVALID};

static void
stop(int sig)
{
    stopped = sig;
    snag_wakeup_send(wake[1]);
}

static void
drop(struct server *s, struct client *c)
{
    if (s->display == c) s->display = NULL;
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
        !line[end - 1u].background && line[end - 1u].style == SNAG_VM_NATIVE) --end;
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
            line[column].background == first->background && line[column].width == 1u &&
            line[column].length <= 1u);
        if (snag_buf_printf(out, ",%zu,%u,%u,%u,", column - start, first->style,
            first->foreground, first->background) < 0 ||
            snag_json_append_string(out, (char *)run.data, run.len) < 0) goto done;
    }
    rc = snag_buf_putc(out, ']');
done:
    snag_buf_free(&run);
    return rc;
}

static int
paint(struct server *s)
{
    struct snag_vm_grid *grid = &s->grid;
    struct snag_buf *out = &s->display->out;
    struct snag_vm_rectangle rect = {.rows = (unsigned int)grid->rows,
        .columns = (unsigned int)grid->columns};
    size_t row = SIZE_MAX, column = SIZE_MAX;
    snag_vm_grid_begin(grid);
    if (snag_vm_terminal_draw(s->terminal, grid, &rect, s->offset, &row, &column) < 0)
        return -1;
    bool visible = row < grid->rows && column < grid->columns;
    if (snag_buf_printf(out, "[%zu,%zu,%d,%d,%d", grid->rows, grid->columns,
        visible ? (int)row : -1, visible ? (int)column : -1,
        snag_vm_terminal_mouse(s->terminal) ? 1 : 0) < 0) return -1;
    if (snag_buf_putc(out, ',') < 0 || snag_json_append_string(out,
        s->panes.len ? (char *)s->panes.data : "", s->panes.len) < 0) return -1;
    for (size_t i = 0u; i < grid->rows; ++i) {
        if (snag_vm_grid_row_changed(grid, i) && row_update(grid, i, out) < 0) return -1;
    }
    if (snag_buf_append(out, "]\n", 2u) < 0) return -1;
    snag_vm_grid_commit(grid, row, column, visible);
    s->dirty = false;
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

static int
panes(void *opaque, const void *bytes, size_t length)
{
    struct server *s = opaque;
    size_t prefix = sizeof(SNAG_WEB_PANES) - 1u;
    if (length <= prefix + 2u || memcmp(bytes, SNAG_WEB_PANES, prefix)) return 0;
    const char *text = (const char *)bytes + prefix;
    length -= prefix + 2u;
    for (size_t i = 0; i < length; ++i)
        if (!text[i] || !strchr("0123456789;,", text[i])) return 0;
    s->panes.max = SIZE_MAX;
    snag_buf_reset(&s->panes);
    return snag_buf_append(&s->panes, text, length);
}

/* Only a caller holding the launch URL can create the PTY, resize it or
 * submit input. Each new stream supersedes the old tab's input lease. */
static int
open_display(struct server *s, struct client *c, char *body, bool open)
{
    char *space = strchr(body, ' ');
    if (!space) return empty(c, "400 Bad Request");
    *space++ = '\0';
    size_t rows, columns;
    if (!number(body, USHRT_MAX, &rows) || !number(space, USHRT_MAX, &columns) ||
        !rows || !columns || rows > SNAG_MEMORY_LIMIT / (2u * sizeof(struct snag_vm_cell)) /
        columns) return empty(c, "400 Bad Request");
    if (snag_vm_grid_resize(&s->grid, rows, columns) < 0) return -1;
    if (!s->terminal) {
        s->terminal = snag_vm_terminal_command(s->argv, (unsigned int)rows,
            (unsigned int)columns, s->vim ? panes : NULL, s);
        if (!s->terminal) return -1;
    } else if (snag_vm_terminal_resize(s->terminal, (unsigned int)rows,
        (unsigned int)columns) < 0) return -1;
    s->offset = 0u;
    s->dirty = true;
    if (!open) return empty(c, "200 OK");
    if (s->display) drop(s, s->display);
    s->display = c;
    s->grid.valid = false;
    (void)snprintf(s->view, sizeof(s->view), "%lu", ++s->generation);
    return snag_buf_printf(&c->out, "HTTP/1.1 200 OK\r\n%sContent-Type: application/x-ndjson\r\n"
        "X-View: %s\r\nX-Vim: %d\r\n\r\n", headers, s->view, s->vim ? 1 : 0);
}

static int
dispatch(struct server *s, struct client *c, const char *request, const char *view)
{
    char *body = (char *)c->in.data + c->body;
    if (!strcmp(request, "POST /open HTTP/1.1"))
        return open_display(s, c, body, true);
    if (!s->display || !view || strcmp(view, s->view)) return empty(c, "409 Conflict");
    if (!strcmp(request, "POST /size HTTP/1.1")) return open_display(s, c, body, false);
    if (!strcmp(request, "POST /scroll HTTP/1.1")) {
        size_t n, rows = snag_vm_terminal_history_rows(s->terminal);
        if (!number(body + (*body == '-'), USHRT_MAX, &n)) return empty(c, "400 Bad Request");
        if (s->offset > rows) s->offset = rows;
        if (*body == '-') s->offset = n < s->offset ? s->offset - n : 0u;
        else s->offset = n < rows - s->offset ? s->offset + n : rows;
        s->dirty = true;
    } else if (!strcmp(request, "POST /input HTTP/1.1")) {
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
parse(struct server *s, struct client *c)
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
        else if (!strcasecmp(key, "X-View")) slot = &view;
        else if (!strcasecmp(key, "Transfer-Encoding")) return empty(c, "400 Bad Request");
        else continue;
        if (*slot) return empty(c, "400 Bad Request");
        *slot = value;
    }
    if (!host || strcmp(host, s->origin + 7u)) return empty(c, "403 Forbidden");
    if (!strcmp(start, "GET / HTTP/1.1"))
        return reply(c, "200 OK", "text/html; charset=utf-8", page, sizeof(page));
    if (!strcmp(start, "GET /terminal.js HTTP/1.1"))
        return reply(c, "200 OK", "text/javascript; charset=utf-8", script, sizeof(script));
    if (strncmp(start, "POST ", 5u)) return empty(c, "404 Not Found");
    if (!origin || strcmp(origin, s->origin) || !auth || strcmp(auth, s->bearer))
        return empty(c, "403 Forbidden");
    if (!length || !number(length, WEB_BODY, &c->length)) return empty(c, "400 Bad Request");
    if (c->in.len < c->body + c->length) return 0;
    if (c->in.len != c->body + c->length) return empty(c, "400 Bad Request");
    if (strcmp(start, "POST /input HTTP/1.1") && memchr(data + c->body, 0, c->length))
        return empty(c, "400 Bad Request");
    return dispatch(s, c, start, view);
}

static int
service(struct server *s, struct client *c, short events)
{
    if (events & (POLLERR | POLLHUP | POLLNVAL)) {
        drop(s, c);
        return 0;
    }
    if (events & POLLOUT) {
        ssize_t n = snag_socket_send(c->fd, c->out.data + c->sent, c->out.len - c->sent);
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
        ssize_t n = snag_socket_recv(c->fd, bytes, sizeof(bytes));
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        if (n <= 0 || c == s->display || snag_buf_append(&c->in, bytes, (size_t)n) < 0)
            drop(s, c);
        else return parse(s, c);
    }
    return 0;
}

static void
admit(struct server *s, int listener)
{
    int fd = snag_socket_accept(listener);
    if (fd < 0) return;
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) {
        struct client *c = s->slots + i;
        if (c->fd >= 0) continue;
        c->fd = fd;
        snag_socket_nodelay(fd);
        c->deadline = snag_monotonic_ms() + 10000u;
        snag_buf_init(&c->in, WEB_HEADERS + WEB_BODY + 1u);
        snag_buf_init(&c->out, SIZE_MAX);
        return;
    }
    (void)snag_socket_close(fd);
}

static int
serve(struct server *s, int listener)
{
    while (!stopped) {
        int pty = snag_vm_terminal_fd(s->terminal);
        bool writing = snag_vm_terminal_writing(s->terminal);
        bool done = s->terminal && pty < 0;
        if (s->display && !s->display->out.len && s->dirty && paint(s) < 0) return -1;
        if (done && (!s->display || !s->display->out.len)) return 0;
        struct pollfd fds[3u + WEB_CLIENTS] = {
            {.fd = listener, .events = POLLIN},
            {.fd = pty, .events = POLLIN | (writing ? POLLOUT : 0)},
            {.fd = wake[0], .events = POLLIN}};
        uint64_t now = snag_monotonic_ms();
        int timeout = -1;
        for (size_t i = 0u; i < WEB_CLIENTS; ++i) {
            struct client *c = s->slots + i;
            if (c->fd >= 0 && (c != s->display || done)) {
                if (now >= c->deadline) drop(s, c);
                else if (timeout < 0 || c->deadline - now < (uint64_t)timeout)
                    timeout = (int)(c->deadline - now);
            }
            fds[i + 3u].fd = c->fd;
            /* Acknowledge input only after the PTY accepts it. */
            fds[i + 3u].events = c->out.len ? POLLOUT : POLLIN;
            if (c->input && writing) fds[i + 3u].events = 0;
        }
        if (done && !s->display) return 0;
        if (poll(fds, WEB_CLIENTS + 3u, timeout) < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (stopped) break;
        if (fds[1].revents) {
            int changed = snag_vm_terminal_step(s->terminal);
            if (changed < 0) return -1;
            if (changed) s->dirty = true;
            if (s->offset > snag_vm_terminal_history_rows(s->terminal)) s->offset = 0u;
            if (snag_vm_terminal_fd(s->terminal) < 0 && s->display)
                s->display->deadline = snag_monotonic_ms() + 2000u;
        }
        for (size_t i = 0u; i < WEB_CLIENTS; ++i) {
            struct client *c = s->slots + i;
            if (c->fd >= 0 && fds[i + 3u].revents &&
                service(s, c, fds[i + 3u].revents) < 0) return -1;
        }
        if (fds[0].revents & POLLIN) admit(s, listener);
    }
    return 0;
}

static int
finish(struct snag_vm_terminal *terminal)
{
    if (!terminal) return 0;
    if (snag_vm_terminal_fd(terminal) >= 0) snag_vm_terminal_stop(terminal);
    /* Allow normal workspace shutdown to checkpoint drafts. A hung child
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

int
snag_web_run(const char *program, bool vim, int argc, char **argv, const char *option)
{
    struct server server = {.vim = vim};
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) server.slots[i].fd = -1;
    char *path = snag_program_path(program);
    const char **command = calloc((size_t)argc + 3u, sizeof(*command));
    int listener = -1, rc = -1;
    struct snag_shutdown shutdown = {0};
    if (!path || !command) goto out;
    size_t count = 0u;
    command[count++] = path;
    if (vim) command[count++] = "vm";
    for (int i = 0; i < argc; ++i) {
        if (argv[i] == option) continue;
        /* Keep a leading positional prompt out of subcommand dispatch. */
        if (count == 1u && argv[i][0] != '-') command[count++] = "--";
        command[count++] = argv[i];
    }
    server.argv = command;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t length = sizeof(address);
    (void)memcpy(server.bearer, "Bearer ", 7u);
    stopped = 0;
    if (snag_random_id(server.bearer + 7u) < 0 || snag_wakeup_create(wake) < 0 ||
        snag_shutdown_install(&shutdown, stop, true) < 0) goto out;
    listener = snag_socket_open(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || snag_socket_bind(listener, (struct sockaddr *)&address, length) < 0 ||
        snag_socket_listen(listener, WEB_CLIENTS) < 0 ||
        getsockname(listener, (struct sockaddr *)&address, &length) < 0) goto out;
    (void)snprintf(server.origin, sizeof(server.origin), "http://127.0.0.1:%u",
        (unsigned int)ntohs(address.sin_port));
    if (printf("Open this private terminal link in your browser (Ctrl-C to stop):\n%s/#%s\n",
        server.origin, server.bearer + 7u) < 0 || fflush(stdout) < 0) goto out;
    rc = serve(&server, listener);
out:
    if (rc < 0) (void)fprintf(stderr, "snajpagent: web terminal: %s\n", strerror(errno));
    if (listener >= 0) (void)snag_socket_close(listener);
    for (size_t i = 0u; i < WEB_CLIENTS; ++i) drop(&server, server.slots + i);
    int status = finish(server.terminal);
    snag_buf_free(&server.panes);
    snag_vm_grid_free(&server.grid);
    snag_shutdown_finish(&shutdown);
    snag_wakeup_close(wake);
    free(command);
    free(path);
    return rc < 0 ? 1 : status;
}
#else
int
snag_web_run(const char *program, bool vim, int argc, char **argv, const char *option)
{
    (void)program;
    (void)vim;
    (void)argc;
    (void)argv;
    (void)option;
    (void)fprintf(stderr, "snajpagent: --web requires a POSIX build with Vim support\n");
    return 2;
}
#endif
