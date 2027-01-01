/* SPDX-License-Identifier: GPL-2.0-only */
#include "tools_remote.h"
#include "base.h"
#include "fs.h"
#include "net.h"
#include "remote.h"
#include "term_host.h"

#include <errno.h>
#include <fcntl.h>
#include <libssh/libssh.h>
#include <libssh/sftp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#else
#include <termios.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#endif

/* A session runs in a private invocation of this binary so blocking key and
 * handshake operations remain cancellable like any other managed command.
 * One event loop owns libssh. Clients of a shared session pass only their own
 * standard streams, never keys or a second set of authentication options. */
struct listener {
    struct listener *next;
    int fd, port;
    char *address, *path;
    int destination;
};

struct block {
    size_t off, len;
    unsigned char data[16384];
};

struct stream {
    struct stream *next;
    ssh_channel channel;
    int control, io[3];
    bool command, ended;
    struct block in, out[2];
};

struct client {
    ssh_session session;
    struct listener *routes;
    struct stream *streams;
    int server;
    bool terminal;
};

#ifdef _WIN32
/* Only a single channel runs in this child. Its private stdin carries VNC
 * bytes. stdout and stderr are drained by the parent's managed pipe readers. */
static bool
active(int fd, short events)
{
    if (fd < 0) return false;
    if (events == SNAG_NET_WRITE) return true;
    DWORD available;
    return !PeekNamedPipe((HANDLE)_get_osfhandle(fd), NULL, 0, NULL, &available, NULL) || available;
}
#else
static volatile sig_atomic_t resized;

static void
resize(int signo)
{
    (void)signo;
    resized = 1;
}

static int
pty_size(ssh_channel channel, bool create)
{
    unsigned int cols = snag_term_host_columns(), rows = snag_term_host_rows();
    const char *term = getenv("TERM");
    if (!cols) cols = 80;
    if (!rows) rows = 24;
    return create ? ssh_channel_request_pty_size(channel, term && *term ? term : "xterm",
        (int)cols, (int)rows) : ssh_channel_change_pty_size(channel, (int)cols, (int)rows);
}

static int
transfer(int fd, void *bytes, size_t size, bool sending)
{
    unsigned char *p = bytes;
    while (size) {
        ssize_t n = sending ? write(fd, p, size) : read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static bool
active(int fd, short events)
{
    struct pollfd p = {fd, events, 0};
    return fd >= 0 && poll(&p, 1, 0) > 0;
}

static int
local_socket(const char *path, const char *host, int port, bool server)
{
    struct sockaddr_un un = {.sun_family = AF_UNIX};
    struct sockaddr_in in = {.sin_family = AF_INET};
    struct sockaddr *addr;
    socklen_t len;
    if (path) {
        if (path[0] != '/' || !snag_strcpy(un.sun_path, sizeof(un.sun_path), path)) return -1;
        addr = (struct sockaddr *)&un;
        len = sizeof(un);
    } else {
        if (port < 1 || port > 65535) return -1;
        in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (host && inet_pton(AF_INET, host, &in.sin_addr) != 1) return -1;
        in.sin_port = htons((uint16_t)port);
        addr = (struct sockaddr *)&in;
        len = sizeof(in);
    }
    int fd = socket(path ? AF_UNIX : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (server && !path) {
        int on = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    }
    if (server ? bind(fd, addr, len) < 0 || listen(fd, SOMAXCONN) < 0 :
        connect(fd, addr, len) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* A fixed header and descriptor transfer precede the three NUL-free fields.
 * A private stream socket (not a datagram) accommodates large commands. */
static int
pass_stdio(int fd, int io[3], bool sending)
{
    char byte = 0;
    struct iovec vec = {&byte, 1};
    /* Older NetBSD evaluates CMSG_SPACE at run time. */
    size_t size = CMSG_SPACE(3 * sizeof(int));
    void *control = calloc(1u, size);
    if (!control) return -1;
    int rc = -1;
    struct msghdr msg = {0};
    msg.msg_iov = &vec;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = size;
    if (!sending && recvmsg(fd, &msg, 0) != 1) goto out;
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    if (!c) goto out;
    if (sending) {
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(3 * sizeof(int));
        memcpy(CMSG_DATA(c), io, 3 * sizeof(int));
        if (sendmsg(fd, &msg, 0) == 1) rc = 0;
        goto out;
    }
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) goto out;
    if (c->cmsg_len != CMSG_LEN(3 * sizeof(int)) || (msg.msg_flags & MSG_CTRUNC)) {
        for (size_t i = 0; CMSG_LEN((i + 1u) * sizeof(int)) <= c->cmsg_len; ++i) {
            int extra;
            memcpy(&extra, (unsigned char *)CMSG_DATA(c) + i * sizeof(int), sizeof(int));
            close(extra);
        }
        goto out;
    }
    memcpy(io, CMSG_DATA(c), 3 * sizeof(int));
    rc = 0;
out:
    free(control);
    return rc;
}

static int
use_session(const char *path, char **args)
{
    int fd = local_socket(path, NULL, 0, false);
    int io[] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
    unsigned char status = 255;
    if (fd < 0 || pass_stdio(fd, io, true) < 0) goto out;
    for (size_t i = 0; i < 3; ++i) {
        uint32_t size = (uint32_t)strlen(args[i]);
        if (transfer(fd, &size, sizeof(size), true) < 0 ||
            transfer(fd, args[i], size, true) < 0) goto out;
    }
    (void)transfer(fd, &status, 1u, false);
out:
    if (fd >= 0) close(fd);
    return status;
}

#endif

static int
load_key(const char *path, ssh_key *key)
{
    int fd = snag_open_read_security_at(-1, path, false);
    if (fd < 0) return -1;
    snag_file_info st;
    struct snag_file_privacy access;
    int rc = -1;
    if (!snag_fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
        (uintmax_t)st.st_size <= SNAG_CONFIG_FILE_MAX && !snag_fd_privacy(fd, &access) &&
        access.effective_owner && access.private_access) {
        /* Read the checked descriptor, including on Unicode Windows paths. */
        struct snag_buf text = {.max = SNAG_CONFIG_FILE_MAX + 1u};
        if (!snag_buf_read(&text, fd) && text.len == (size_t)st.st_size &&
            !memchr(text.data, 0, text.len) && !snag_buf_terminate(&text))
            rc = ssh_pki_import_privkey_base64((char *)text.data, "", NULL, NULL, key);
        snag_secret_clear(text.data, text.len);
        snag_buf_free(&text);
    }
    close(fd);
    return rc;
}

static int
login_server(ssh_session s, char **args)
{
    bool no = false;
    long timeout = 10;
    char hosts[SNAG_PATH_MAX_BYTES + 16];
    if (strpbrk(args[0], "%\r\n") || strlen(args[0]) > SNAG_PATH_MAX_BYTES) return -1;
    snprintf(hosts, sizeof(hosts), "%s/known_hosts", args[0]);
    if (ssh_options_set(s, SSH_OPTIONS_PROCESS_CONFIG, &no) != SSH_OK ||
        ssh_options_set(s, SSH_OPTIONS_HOST, args[1]) != SSH_OK ||
        ssh_options_set(s, SSH_OPTIONS_USER, args[2]) != SSH_OK ||
        ssh_options_set(s, SSH_OPTIONS_PORT_STR, args[3]) != SSH_OK ||
        ssh_options_set(s, SSH_OPTIONS_TIMEOUT, &timeout) != SSH_OK ||
        ssh_options_set(s, SSH_OPTIONS_KNOWNHOSTS, hosts) != SSH_OK ||
        ssh_options_set(s, SSH_OPTIONS_GLOBAL_KNOWNHOSTS, hosts) != SSH_OK ||
        ssh_connect(s) != SSH_OK) return -1;
    /* A changed or unknown key fails before attempting client authentication. */
    if (ssh_session_is_known_server(s) != SSH_KNOWN_HOSTS_OK) {
        fputs("SSH host key is not pinned in the active dotdir\n", stderr);
        return -1;
    }
    int rc;
    if (*args[4]) {
        ssh_key key = NULL;
        if (load_key(args[4], &key) != SSH_OK) return -1;
        rc = ssh_userauth_publickey(s, NULL, key);
        ssh_key_free(key);
    } else {
        rc = ssh_userauth_publickey_auto(s, NULL, "");
    }
    return rc == SSH_AUTH_SUCCESS ? 0 : -1;
}

static int
copy_file(ssh_session session, int control, bool upload, const char *path, const char *remote)
{
    int rc = 1;
    int fd = -1;
    snag_file_info st;
    sftp_file file = NULL;
    sftp_session fs = sftp_new(session);
    if (!fs || sftp_init(fs) != SSH_OK) goto out;
    /* Open the source before truncating a destination. Neither direction
     * interprets globs, flags, a command line or a remote shell string. */
    if (upload) {
        fd = snag_open_read(path, false);
        if (fd < 0 || snag_fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) goto out;
        file = sftp_open(fs, remote, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (!file) goto out;
    } else {
        file = sftp_open(fs, remote, O_RDONLY, 0);
        if (!file) goto out;
        sftp_attributes attr = sftp_fstat(file);
        if (!attr) goto out;
        bool regular = attr->type == SSH_FILEXFER_TYPE_REGULAR;
        sftp_attributes_free(attr);
        if (!regular) goto out;
#ifdef _WIN32
        fd = snag_create_private_at(-1, path, false);
        if (fd < 0 || snag_truncate(fd, 0) < 0) goto out;
#else
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NONBLOCK | O_NOFOLLOW, 0600);
#endif
        if (fd < 0 || snag_fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) goto out;
    }
    while (!active(control, SNAG_NET_READ)) {
        unsigned char data[32768];
        ssize_t n = upload ? read(fd, data, sizeof(data)) : sftp_read(file, data, sizeof(data));
        if (n < 0) break;
        if (!n) {
            rc = 0;
            break;
        }
        size_t used = 0;
        while (used < (size_t)n) {
            size_t left = (size_t)n - used;
            ssize_t sent = upload ? sftp_write(file, data + used, left) :
                write(fd, data + used, left);
            if (sent <= 0) goto out;
            used += (size_t)sent;
        }
    }
out:
    if (file && sftp_close(file) != SSH_OK) rc = 1;
    if (fs) sftp_free(fs);
    if (fd >= 0 && close(fd) < 0) rc = 1;
    return rc;
}

#ifndef _WIN32
static void
free_listener(struct listener *l)
{
    if (l->fd >= 0) {
        close(l->fd);
        if (l->address[0] == '/') unlink(l->address);
    }
    free(l->path);
    free(l->address);
    free(l);
}

static int
listen_route(struct client *c, bool add, const char *address, const char *spec)
{
    json_t *service = json_loads(spec, JSON_REJECT_DUPLICATES, NULL);
    if (!service) return 1;
    bool reverse = json_is_true(json_object_get(service, "reverse"));
    int local = (int)json_integer_value(json_object_get(service, "local"));
    int remote = (int)json_integer_value(json_object_get(service, "remote"));
    const char *path = json_string_value(json_object_get(service, "socket"));
    const char *host = json_string_value(json_object_get(service, "bind"));
    if (!host) host = "127.0.0.1";
    struct listener **slot = &c->routes;
    while (*slot && (reverse != ((*slot)->fd < 0) || strcmp((*slot)->address, address)))
        slot = &(*slot)->next;
    struct listener *l = *slot;
    int rc = 1;
    if (!add) {
        if (!l || (reverse && ssh_channel_cancel_forward(c->session, host,
                l->port) != SSH_OK)) goto out;
        *slot = l->next;
        free_listener(l);
    } else {
        if (l) goto out;
        l = calloc(1u, sizeof(*l));
        if (!l) goto out;
        l->fd = -1;
        l->address = strdup(address);
        l->port = reverse ? remote : local;
        l->destination = reverse ? local : remote;
        if (!l->address || (path && !(l->path = strdup(path)))) goto failed;
        if (reverse) {
            /* libssh identifies accepted reverse channels by port, not bind address. */
            for (struct listener *other = c->routes; other; other = other->next)
                if (other->fd < 0 && other->port == remote) goto failed;
            if (ssh_channel_listen_forward(c->session, host, remote, NULL) != SSH_OK) goto failed;
        } else {
            l->fd = local_socket(local ? NULL : address, local ? host : NULL, local, true);
            if (l->fd < 0) goto failed;
        }
        *slot = l;
    }
    rc = 0;
    goto out;
failed:
    free_listener(l);
out:
    json_decref(service);
    return rc;
}

#endif

static int
stream_open(struct client *c, int control, int io[3], const char *command, const char *path,
    int port, ssh_channel existing)
{
    ssh_channel ch = existing ? existing : ssh_channel_new(c->session);
    if (!ch) return -1;
    if (command) {
        if (ssh_channel_open_session(ch) != SSH_OK) goto failed;
#ifndef _WIN32
        if (c->terminal) {
            /* This is the private child PTY. The outer wrapper owns and
             * restores the workstation's terminal, including on failure. */
            struct termios mode;
            struct sigaction action = {.sa_handler = resize};
            sigemptyset(&action.sa_mask);
            if (sigaction(SIGWINCH, &action, NULL) < 0 ||
                tcgetattr(STDIN_FILENO, &mode) < 0 || pty_size(ch, true) != SSH_OK ||
                snag_remote_raw(&mode) < 0) goto failed;
        }
#endif
        if (ssh_channel_request_exec(ch, command) != SSH_OK ||
            (!c->terminal && ssh_channel_send_eof(ch) != SSH_OK)) goto failed;
    } else if (!existing) {
        int rc = path ? ssh_channel_open_forward_unix(ch, path, "127.0.0.1", 0) :
            ssh_channel_open_forward(ch, "127.0.0.1", port, "127.0.0.1", 0);
        if (rc != SSH_OK) goto failed;
    }
    struct stream *s = calloc(1u, sizeof(*s));
    if (!s) goto failed;
    s->control = control;
    s->command = command != NULL;
    s->ended = s->command && !c->terminal;
    s->channel = ch;
    memcpy(s->io, io, sizeof(s->io));
    s->next = c->streams;
    c->streams = s;
    return 0;
failed:
    ssh_channel_free(ch);
    return -1;
}

static int
dispatch(struct client *c, int control, int io[3], char **args)
{
    const char *action = args[0];
#ifndef _WIN32
    if (!strcmp(action, "add") || !strcmp(action, "remove"))
        return listen_route(c, !strcmp(action, "add"), args[1], args[2]);
#endif
    if (!strcmp(action, "upload") || !strcmp(action, "download"))
        return copy_file(c->session, control, !strcmp(action, "upload"), args[1], args[2]);
    bool command = c->terminal || !strcmp(action, "exec");
    if (!command && strcmp(action, "desktop")) return 255;
    int port = command ? 0 : atoi(args[1]);
    return stream_open(c, control, io, command ? args[1] : NULL, NULL, port, NULL) ? 255 : -1;
}

#ifndef _WIN32
static void
complete(int fd, int io[3], int rc)
{
    if (fd >= 0) {
        unsigned char status = (unsigned char)rc;
        (void)transfer(fd, &status, 1u, true);
        close(fd);
    }
    for (int i = 0; i < 3; ++i)
        if (io[i] >= 0 && (!i || io[i] != io[0])) close(io[i]);
}

static void
receive_request(struct client *c)
{
    int fd = accept(c->server, NULL, NULL);
    if (fd < 0) return;
    int io[3] = {-1, -1, -1};
    char *args[3] = {0};
    int rc = 255;
    struct timeval limit = {2, 0};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) < 0 ||
        pass_stdio(fd, io, false) < 0) goto out;
    for (int i = 0; i < 3; ++i) {
        uint32_t size;
        if (transfer(fd, &size, sizeof(size), false) < 0 || size > SNAG_TOOL_COMMAND_MAX)
            goto out;
        args[i] = malloc((size_t)size + 1u);
        if (!args[i] || transfer(fd, args[i], size, false) < 0) goto out;
        args[i][size] = 0;
    }
    rc = dispatch(c, fd, io, args);
out:
    for (int i = 0; i < 3; ++i) free(args[i]);
    if (rc >= 0) complete(fd, io, rc);
}

static void
forward(struct client *c)
{
    bool reverse = false;
    for (struct listener *l = c->routes; l; l = l->next) {
        if (l->fd < 0) reverse = true;
        if (!active(l->fd, SNAG_NET_READ)) continue;
        int fd = accept(l->fd, NULL, NULL);
        if (fd < 0) continue;
        int io[] = {fd, fd, -1};
        if (stream_open(c, -1, io, NULL, l->path, l->destination, NULL)) close(fd);
    }
    if (!reverse) return;
    int port = 0;
    ssh_channel ch = ssh_channel_open_forward_port(c->session, 0, &port, NULL, NULL);
    if (!ch) return;
    for (struct listener *l = c->routes; l; l = l->next) {
        if (l->fd >= 0 || l->port != port) continue;
        int fd = local_socket(NULL, NULL, l->destination, false);
        if (fd < 0) break;
        int io[] = {fd, fd, -1};
        if (stream_open(c, -1, io, NULL, NULL, 0, ch)) close(fd);
        return;
    }
    ssh_channel_free(ch);
}

#endif

/* Run a bounded step per channel. If one reader stalls, keep processing
 * unrelated commands, HTTP requests and desktop traffic on the same login. */
static int
step(struct stream *s, bool *progress)
{
    if (active(s->control, SNAG_NET_READ)) return 255;
    ssh_channel ch = s->channel;
    bool buffered = false;
    for (int i = 0; i < (s->command ? 2 : 1); ++i) {
        struct block *b = &s->out[i];
        if (!b->len) {
            int n = ssh_channel_read_nonblocking(ch, b->data, sizeof(b->data), i);
            if (n < 0 && n != SSH_EOF && n != SSH_AGAIN) return 255;
            if (n > 0) {
                b->off = 0;
                b->len = (size_t)n;
            }
        }
        if (!b->len) continue;
        buffered = true;
        if (!active(s->io[i + 1], SNAG_NET_WRITE)) continue;
        ssize_t n = write(s->io[i + 1], b->data + b->off, b->len);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (n <= 0) return 255;
        b->off += (size_t)n;
        b->len -= (size_t)n;
        *progress = true;
    }
    if (!buffered && (ssh_channel_is_eof(ch) || ssh_channel_is_closed(ch))) {
        if (!s->command) return 0;
        uint32_t status = 255;
        int rc = ssh_channel_get_exit_state(ch, &status, NULL, NULL);
        if (rc == SSH_AGAIN && !ssh_channel_is_closed(ch)) return -1;
        return rc == SSH_OK && status <= 255 ? (int)status : 255;
    }
    if (s->ended) return -1;
    struct block *b = &s->in;
    if (!b->len && active(s->io[0], SNAG_NET_READ)) {
        ssize_t n = read(s->io[0], b->data, sizeof(b->data));
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return -1;
        if (n < 0) return 255;
        if (!n) {
            s->ended = true;
            if (ssh_channel_send_eof(ch) != SSH_OK) return 255;
        }
        b->off = 0;
        b->len = (size_t)n;
    }
    if (b->len && ssh_channel_window_size(ch)) {
        int n = ssh_channel_write(ch, b->data + b->off, (uint32_t)b->len);
        if (n < 0 && n != SSH_AGAIN) return 255;
        if (n > 0) {
            b->off += (size_t)n;
            b->len -= (size_t)n;
            *progress = true;
        }
    }
    return -1;
}

static void
finish(struct stream **slot, int rc)
{
    struct stream *s = *slot;
    *slot = s->next;
    ssh_channel_free(s->channel);
#ifdef _WIN32
    (void)rc;
#else
    if (s->control >= 0 || s->io[0] != STDIN_FILENO) complete(s->control, s->io, rc);
#endif
    free(s);
}

static int
serve(struct client *c)
{
    ssh_session session = c->session;
    uint64_t keepalive = snag_monotonic_ms() + 20000u;
    ssh_event event = ssh_event_new();
    int result = 255;
    if (!event) return result;
    if (ssh_event_add_session(event, session) != SSH_OK) goto out;
    while (ssh_is_connected(session)) {
        bool progress = false;
#ifndef _WIN32
        if (active(c->server, SNAG_NET_READ)) receive_request(c);
        if (c->terminal && resized) {
            resized = 0;
            if (pty_size(c->streams->channel, false) != SSH_OK) break;
        }
        forward(c);
#endif
        ssh_set_blocking(session, 0);
        int rc = ssh_event_dopoll(event, 0);
        if (rc == SSH_ERROR) break;
        struct stream **slot = &c->streams;
        while (*slot) {
            int status = step(*slot, &progress);
            if (status < 0) slot = &(*slot)->next;
            else {
                finish(slot, status);
                if (c->server < 0) {
                    result = status;
                    goto out;
                }
            }
        }
        ssh_set_blocking(session, 1);
        uint64_t now = snag_monotonic_ms();
        if (now >= keepalive) {
            if (ssh_send_ignore(session, "") != SSH_OK) break;
            keepalive = now + 20000u;
        }
        if (progress) continue;
        snag_socket_event wait[] = {{ssh_get_fd(session), SNAG_NET_READ, 0},
            {(snag_socket)c->server, SNAG_NET_READ, 0}};
        if (ssh_get_status(session) & SSH_WRITE_PENDING) wait[0].events |= SNAG_NET_WRITE;
        int delay = c->streams ? 5 : c->routes ? 30 : 1000;
        if (snag_socket_poll(wait, c->server < 0 ? 1u : 2u, delay) < 0 && errno != EINTR) break;
    }
out:
    ssh_event_free(event);
    return result;
}

int
snag_ssh_main(int argc, char **argv)
{
    if (argc != 9) return 255;
#ifdef _WIN32
    if (*argv[5] || !snag_string_in(argv[6], "exec desktop upload download")) return 255;
    if (_setmode(0, _O_BINARY) < 0 || _setmode(1, _O_BINARY) < 0 ||
        _setmode(2, _O_BINARY) < 0) return 255;
#else
    if (*argv[5]) return use_session(argv[5], argv + 6);
#endif
    struct client c = {.server = -1, .terminal = !strcmp(argv[6], "terminal")};
    int rc = 255;
    if (ssh_init() != SSH_OK) return rc;
    c.session = ssh_new();
    if (!c.session || login_server(c.session, argv) < 0) {
        fputs("SSH connection failed; check the host, pin and identity\n", stderr);
        goto out;
    }
    int io[] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
#ifndef _WIN32
    if (!strcmp(argv[6], "open")) {
        c.server = local_socket(argv[7], NULL, 0, true);
        if (c.server < 0) goto out;
    } else
#endif
    {
        rc = dispatch(&c, -1, io, argv + 6);
        if (rc >= 0) goto out;
    }
    rc = serve(&c);
out:
#ifndef _WIN32
    if (c.server >= 0) {
        close(c.server);
        unlink(argv[7]);
    }
    while (c.routes) {
        struct listener *l = c.routes;
        c.routes = l->next;
        free_listener(l);
    }
#endif
    while (c.streams) finish(&c.streams, 255);
    if (c.session) {
        ssh_disconnect(c.session);
        ssh_free(c.session);
    }
    ssh_finalize();
    return rc;
}
