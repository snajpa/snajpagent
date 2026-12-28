/* SPDX-License-Identifier: GPL-2.0-only */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__NetBSD__) && !defined(_NETBSD_SOURCE)
#define _NETBSD_SOURCE
#endif
#include "session_host.h"
#include "base.h"
#include "fs.h"
#include "term_host.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32) && !defined(SNAJPAGENT_IOS)
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#if defined(__linux__)
#include <pty.h>
#elif defined(__FreeBSD__)
#include <libutil.h>
#else
#include <util.h>
#endif
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#define SNAG_SESSION_NATIVE 1
#if defined(__NetBSD__) && !defined(LOCAL_PEEREID)
#define SNAG_SESSION_MESSAGE_CREDENTIALS 1
#endif
#endif

bool
snag_session_host_supported(void)
{
#ifdef SNAG_SESSION_NATIVE
    return true;
#else
    return false;
#endif
}

size_t
snag_session_packet_length(const struct snag_session_packet *packet)
{
    const unsigned char *p = packet->bytes + 4u;
    return (size_t)p[0] | (size_t)p[1] << 8u | (size_t)p[2] << 16u | (size_t)p[3] << 24u;
}

enum snag_session_message
snag_session_packet_type(const struct snag_session_packet *packet)
{
    return (enum snag_session_message)packet->bytes[3];
}

bool
snag_session_ready_id(const struct snag_session_packet *packet, char id[SNAG_ID_HEX_LEN + 1u])
{
    if (snag_session_packet_type(packet) != SNAG_SESSION_READY ||
        snag_session_packet_length(packet) != SNAG_ID_HEX_LEN) return false;
    memcpy(id, packet->bytes + SNAG_SESSION_HEADER, SNAG_ID_HEX_LEN);
    id[SNAG_ID_HEX_LEN] = '\0';
    return snag_hex_is_lower(id, SNAG_ID_HEX_LEN);
}

int
snag_session_packet_set(struct snag_session_packet *packet, enum snag_session_message type,
                         const void *data, size_t length)
{
    if (type < SNAG_SESSION_RESERVE || type > SNAG_SESSION_COMMAND ||
        length > SNAG_SESSION_FRAME_MAX || (length && !data)) return snag_errno(EINVAL);
    packet->bytes[0] = 'S';
    packet->bytes[1] = 'A';
    packet->bytes[2] = 5u;
    packet->bytes[3] = (unsigned char)type;
    for (size_t i = 0u; i < 4u; ++i) packet->bytes[4u + i] = (unsigned char)(length >> (8u * i));
    if (length) memcpy(packet->bytes + SNAG_SESSION_HEADER, data, length);
    packet->used = SNAG_SESSION_HEADER + length;
    packet->offset = 0u;
    return 0;
}

int
snag_session_commit_set(struct snag_session_packet *packet, const unsigned char geometry[4],
                         const struct snag_terminal_profile *profile)
{
    unsigned char data[SNAG_SESSION_COMMIT_BYTES + SNAG_ID_HEX_LEN];
    if (!snag_terminal_profile_ansi(profile)) return snag_errno(ENOTSUP);
    memcpy(data, geometry, 4u);
    memcpy(data + 4u, profile->term, SNAG_TERMINAL_NAME_BYTES);
    memcpy(data + 4u + SNAG_TERMINAL_NAME_BYTES, profile->sty, SNAG_TERMINAL_NAME_BYTES);
    memcpy(data + 4u + 2u * SNAG_TERMINAL_NAME_BYTES, profile->tmux, SNAG_TERMINAL_NAME_BYTES);
    memcpy(data + 4u + 3u * SNAG_TERMINAL_NAME_BYTES, profile->pane, SNAG_TERMINAL_NAME_BYTES);
    size_t length = SNAG_SESSION_COMMIT_BYTES;
    if (profile->web_audio[0]) {
        memcpy(data + length, profile->web_audio, SNAG_ID_HEX_LEN);
        length += SNAG_ID_HEX_LEN;
    }
    return snag_session_packet_set(packet, SNAG_SESSION_COMMIT, data, length);
}

#ifdef SNAG_SESSION_NATIVE
extern char **environ;

static int
launch_descriptor(int *fd)
{
    if (*fd > 4) return 0;
#ifdef F_DUPFD_CLOEXEC
    int copy = fcntl(*fd, F_DUPFD_CLOEXEC, 5);
#else
    int copy = fcntl(*fd, F_DUPFD, 5);
#endif
    if (copy < 0) return -1;
    if (snag_fd_cloexec(copy) < 0) {
        int error = errno;
        (void)close(copy);
        return snag_errno(error);
    }
    (void)close(*fd);
    *fd = copy;
    return 0;
}

static void
launch_exec(char *const arguments[], int pair[2], int master, int slave,
    struct snag_session_packet *failure)
{
    /* Signals stay blocked until inherited callbacks have been reset. This
     * child of the threaded workspace uses only async-signal-safe operations. */
    struct sigaction defaults = {.sa_handler = SIG_DFL};
    sigemptyset(&defaults.sa_mask);
    for (int number = 1; number < NSIG; ++number) {
        struct sigaction inherited;
        if (sigaction(number, NULL, &inherited) == 0 &&
            inherited.sa_handler != SIG_IGN && inherited.sa_handler != SIG_DFL &&
            sigaction(number, &defaults, NULL) < 0) goto fail;
    }
    (void)close(pair[0]);
    if (setpgid(0, 0) < 0 || dup2(pair[1], 3) < 0 || dup2(master, 4) < 0) goto fail;
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd)
        if (dup2(slave, fd) < 0) goto fail;
    (void)close(master);
    (void)close(slave);
    sigset_t empty;
    sigemptyset(&empty);
    if (sigprocmask(SIG_SETMASK, &empty, NULL) < 0) goto fail;
    /* pair[1] remains close-on-exec, available only to report exec failure. */
    execve(arguments[0], arguments, environ);
fail:
    (void)snag_session_packet_write(pair[1], failure);
    _exit(125);
}

int
snag_session_launch(const char *program, const struct snag_term_host *terminal,
    const char *dotdir, const char *id, const char *name, const char *cwd,
    const char *endpoint, const char *nick, uint64_t *child)
{
    int pair[2], master = -1, slave = -1;
    if (!program || program[0] != '/') return snag_errno(EINVAL);
    if (!!endpoint != !!nick || (endpoint && (id || !cwd))) return snag_errno(EINVAL);
    if (snag_session_stream_pair(pair) < 0) return -1;
    /* A temporary PTY retains the original cooked modes and current geometry
     * through exec, even if the workspace's real terminal disappears meanwhile.
     * Its inherited master stays open until the owner has made its own PTY. */
    struct winsize geometry = {.ws_row = 24u, .ws_col = 80u};
    struct termios modes;
    if (terminal) modes = terminal->input_mode;
    int error;
    if (terminal && ioctl(STDIN_FILENO, TIOCGWINSZ, &geometry) < 0) {
        error = errno;
        goto out;
    }
    /* The private classic renderer needs its minimum width even while the
     * semantic workspace displays a narrower terminal or a hidden split. */
    if (geometry.ws_col < SNAG_TERM_MIN_COLUMNS) geometry.ws_col = SNAG_TERM_MIN_COLUMNS;
    if (openpty(&master, &slave, NULL, terminal ? &modes : NULL, &geometry) < 0 ||
        snag_fd_cloexec(master) < 0 || snag_fd_cloexec(slave) < 0 ||
        launch_descriptor(&pair[0]) < 0 || launch_descriptor(&pair[1]) < 0 ||
        launch_descriptor(&master) < 0 || launch_descriptor(&slave) < 0) {
        error = errno;
        goto out;
    }
    char *const arguments[] = {(char *)program, "--internal-session-owner",
        (char *)dotdir, id ? "--resume" : "--new", (char *)(id ? id : name ? name : ""),
        (char *)cwd, (char *)endpoint, (char *)nick, NULL};
    struct snag_session_packet failure = {0};
    const char message[] = "Cannot start session owner";
    (void)snag_session_packet_set(&failure, SNAG_SESSION_ERROR, message, sizeof(message) - 1u);
    sigset_t blocked, previous;
    sigfillset(&blocked);
    error = pthread_sigmask(SIG_BLOCK, &blocked, &previous);
    if (error) goto out;
    pid_t pid = fork();
    error = pid < 0 ? errno : 0;
    if (!pid) launch_exec(arguments, pair, master, slave, &failure);
    (void)pthread_sigmask(SIG_SETMASK, &previous, NULL);
    if (pid > 0) *child = (uint64_t)pid;
out:
    (void)close(pair[1]);
    if (master >= 0) (void)close(master);
    if (slave >= 0) (void)close(slave);
    if (!error) return pair[0];
    (void)close(pair[0]);
    return snag_errno(error);
}

void
snag_session_launch_reap(uint64_t *child)
{
    if (!*child) return;
    pid_t rc = waitpid((pid_t)*child, NULL, WNOHANG);
    if (rc > 0 || (rc < 0 && errno == ECHILD)) *child = 0u;
}

void
snag_session_process_close(struct snag_session_process *process)
{
    if (process->peer >= 0) (void)close(process->peer);
    if (process->slave >= 0) (void)close(process->slave);
    if (process->master >= 0) (void)close(process->master);
    process->master = process->slave = process->peer = -1;
}

int
snag_session_process_start(struct snag_session_process *process)
{
    struct termios modes;
    struct winsize geometry;
    struct stat terminal, other;
    int pair[2] = {-1, -1};
    *process = (struct snag_session_process){.master = -1, .slave = -1, .peer = -1};

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || !isatty(STDERR_FILENO))
        return snag_errno(ENOTTY);
    if (fstat(STDIN_FILENO, &terminal) < 0) return -1;
    for (int fd = STDOUT_FILENO; fd <= STDERR_FILENO; ++fd) {
        if (fstat(fd, &other) < 0) return -1;
        if (other.st_rdev != terminal.st_rdev) return snag_errno(ENOTTY);
    }
    if (snag_terminal_profile_capture(&process->profile) < 0) return -1;
    if (tcgetattr(STDIN_FILENO, &modes) < 0 ||
        ioctl(STDIN_FILENO, TIOCGWINSZ, &geometry) < 0) return -1;
    if (geometry.ws_col && geometry.ws_col < SNAG_TERM_MIN_COLUMNS) return snag_errno(ENOTTY);
    if (openpty(&process->master, &process->slave, NULL, NULL, NULL) < 0) goto fail;
    int flags = fcntl(process->master, F_GETFL);
    if (flags < 0 || fcntl(process->master, F_SETFL, flags | O_NONBLOCK) < 0 ||
        snag_fd_cloexec(process->master) < 0 || snag_fd_cloexec(process->slave) < 0 ||
        tcsetattr(process->slave, TCSANOW, &modes) < 0 ||
        ioctl(process->slave, (unsigned int)TIOCSWINSZ, &geometry) < 0 ||
        snag_session_stream_pair(pair) < 0) goto fail;
    pid_t child = fork();
    if (child < 0) goto fail;
    if (!child) {
        (void)close(pair[0]);
        process->peer = pair[1];
        /* Startup/cleanup owns the private PTY; the application installs its
         * normal shutdown handlers before publishing the live session. */
        struct sigaction ignore = {.sa_handler = SIG_IGN};
        sigemptyset(&ignore.sa_mask);
        if (sigaction(SIGHUP, &ignore, NULL) < 0 ||
            sigaction(SIGTTOU, &ignore, NULL) < 0 || setsid() < 0 ||
            ioctl(process->slave, TIOCSCTTY, 0) < 0 ||
            tcsetpgrp(process->slave, getpgrp()) < 0) _exit(125);
        for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd)
            if (dup2(process->slave, fd) < 0) _exit(125);
        return 0;
    }
    (void)close(pair[1]);
    (void)close(process->master);
    (void)close(process->slave);
    process->master = process->slave = -1;
    process->peer = pair[0];
    process->child = (uint64_t)child;
    return 1;
fail: {
        int saved = errno;
        if (pair[0] >= 0) (void)close(pair[0]);
        if (pair[1] >= 0) (void)close(pair[1]);
        snag_session_process_close(process);
        return snag_errno(saved);
    }
}

static int
private_directory(int fd)
{
    struct stat st;
    if (fstat(fd, &st) < 0) return -1;
    if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077u))
        return snag_errno(EACCES);
    return 0;
}

#ifndef __ANDROID__
static int
child_call(int (*call)(const void *), const void *argument)
{
    /* The callback uses only async-signal-safe operations. Inherited handlers
     * cannot run against the multithreaded owner's copied state. */
    sigset_t blocked, previous;
    sigfillset(&blocked);
    int error = pthread_sigmask(SIG_BLOCK, &blocked, &previous);
    if (error) return snag_errno(error);
    pid_t child = fork();
    int saved = errno;
    if (!child) {
        int rc = call(argument);
        error = rc < 0 ? errno : 0;
        /* Exit status has eight bits; an oversized error must not truncate
         * into apparent success. */
        _exit(error >= 0 && error <= 255 ? error : EIO);
    }
    error = pthread_sigmask(SIG_SETMASK, &previous, NULL);
    if (child < 0) return snag_errno(saved);
    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) return -1;
    if (error) return snag_errno(error);
    if (!WIFEXITED(status)) return snag_errno(EIO);
    error = WEXITSTATUS(status);
    return error ? snag_errno(error) : 0;
}

#endif

static int
stream_prepare(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 || snag_fd_cloexec(fd) < 0)
        return -1;
#ifdef SO_NOSIGPIPE
    int yes = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) < 0) return -1;
#endif
#ifdef SNAG_SESSION_MESSAGE_CREDENTIALS
    /* NetBSD inherits this listener option into newly connected sockets, so
     * credentials accompany the first write even before accept runs. */
    int credentials = 1;
    if (setsockopt(fd, 0, LOCAL_CREDS, &credentials, sizeof(credentials)) < 0) return -1;
#endif
    return 0;
}

static int
stream_socket(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (stream_prepare(fd) < 0) {
        int saved = errno;
        (void)close(fd);
        return snag_errno(saved);
    }
    return fd;
}

#ifdef SNAG_SESSION_MESSAGE_CREDENTIALS
struct credential_call {
    int fd;
    void *control;
    size_t size, offset, alignment;
};

static int
credential_peek(const void *argument)
{
    const struct credential_call *call = argument;
    unsigned char byte;
    struct iovec data = {&byte, 1u};
    struct msghdr message = {0};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = call->control;
    message.msg_controllen = call->size;
    ssize_t count = recvmsg(call->fd, &message, MSG_PEEK);
    if (count < 0) return -1;
    if (!count) return snag_errno(ECONNRESET);
    if (message.msg_flags & MSG_CTRUNC) return snag_errno(EPROTO);
    if (message.msg_controllen < sizeof(struct cmsghdr)) return snag_errno(EPROTO);
    struct cmsghdr *header = call->control;
    size_t fixed = offsetof(struct sockcred, sc_groups);
    if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_CREDS ||
        header->cmsg_len < call->offset + fixed || header->cmsg_len > message.msg_controllen)
        return snag_errno(EPROTO);
    struct sockcred credentials;
    memcpy(&credentials, (unsigned char *)call->control + call->offset, fixed);
    if (credentials.sc_ngroups < 0 || credentials.sc_ngroups > NGROUPS_MAX)
        return snag_errno(EPROTO);
    size_t payload = SOCKCREDSIZE(credentials.sc_ngroups);
    size_t padding = (call->alignment - payload % call->alignment) % call->alignment;
    if (header->cmsg_len != call->offset + payload ||
        message.msg_controllen != call->offset + payload + padding)
        return snag_errno(EPROTO);
    return credentials.sc_euid == geteuid() ? 0 : snag_errno(EACCES);
}
#endif /* SNAG_SESSION_MESSAGE_CREDENTIALS */

int
snag_session_peer_verify(int fd)
{
    if (fd < 0) return snag_errno(EBADF);
#if defined(SNAG_SESSION_MESSAGE_CREDENTIALS)
    struct pollfd ready = {fd, POLLIN, 0};
    int rc = poll(&ready, 1u, 0);
    if (rc < 0) return errno == EINTR ? 0 : -1;
    if (!rc) return 0;
    /* Keep peeked ancillary descriptors out of the long-lived owner even on
     * kernels that externalize SCM_RIGHTS during MSG_PEEK. No frame is consumed. */
    struct credential_call call = {.fd = fd, .size = CMSG_SPACE(SOCKCREDSIZE(NGROUPS_MAX)),
        .offset = CMSG_LEN(0), .alignment = CMSG_SPACE(1) - CMSG_LEN(0)};
    /* Old NetBSD CMSG macros query libc's runtime alignment. Evaluate them
     * before fork, not in the syscall-only receiver. malloc provides alignment. */
    if (!call.alignment || call.offset > call.size) return snag_errno(EIO);
    call.control = malloc(call.size);
    if (!call.control) return -1;
    rc = child_call(credential_peek, &call);
    int saved = errno;
    free(call.control);
    if (rc < 0) {
        if (saved == EAGAIN || saved == EWOULDBLOCK || saved == EINTR) return 0;
        return snag_errno(saved);
    }
#elif defined(__linux__)
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0) return -1;
    if (size != sizeof(peer) || peer.uid != geteuid()) return snag_errno(EACCES);
#elif defined(__NetBSD__)
    struct unpcbid peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, 0, LOCAL_PEEREID, &peer, &size) < 0) return -1;
    if (size != sizeof(peer) || peer.unp_euid != geteuid()) return snag_errno(EACCES);
#else
    uid_t user;
    gid_t group;
    if (getpeereid(fd, &user, &group) < 0) return -1;
    if (user != geteuid()) return snag_errno(EACCES);
#endif
    return 1;
}

static int
endpoint_address(int dir_fd, const char *dir_path, bool view, struct sockaddr_un *address)
{
    if (private_directory(dir_fd) < 0) return -1;
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
#ifndef __linux__
    address->sun_len = sizeof(*address);
#endif
    (void)dir_path;
#ifdef __ANDROID__
    /* The Android shell can bind abstract sockets, but not socket files. Use
     * the held private directory as the namespace. Both endpoints still check
     * SO_PEERCRED; a matching name alone never authorizes a connection. */
    struct stat st;
    if (fstat(dir_fd, &st) < 0) return -1;
    int count = snprintf(address->sun_path, sizeof(address->sun_path),
        "@snajpagent-%u-%llu-%llu-%c", (unsigned int)geteuid(),
        (unsigned long long)st.st_dev, (unsigned long long)st.st_ino, view ? 'v' : 't');
    address->sun_path[0] = 0;
#else
    int count = snprintf(address->sun_path, sizeof(address->sun_path),
                          "%s", view ? SNAG_SESSION_VIEW_ENDPOINT : SNAG_SESSION_ENDPOINT);
#endif
    if (count < 0 || (size_t)count >= sizeof(address->sun_path)) return snag_errno(ENAMETOOLONG);
    return 0;
}

#ifdef __ANDROID__
static int
endpoint_link(int fd, int dir_fd, const struct sockaddr_un *address, bool create)
{
    (void)dir_fd;
    const struct sockaddr *socket_address = (const struct sockaddr *)address;
    return create ? bind(fd, socket_address, sizeof(*address)) :
        connect(fd, socket_address, sizeof(*address));
}
#else
struct endpoint_call {
    int fd, directory;
    const struct sockaddr_un *address;
    bool create;
};

static int
endpoint_child(const void *argument)
{
    const struct endpoint_call *call = argument;
    if (fchdir(call->directory) < 0) return -1;
    if (call->create) {
        (void)umask(0177);
        return bind(call->fd, (const struct sockaddr *)call->address, sizeof(*call->address));
    }
    return connect(call->fd, (const struct sockaddr *)call->address, sizeof(*call->address));
}

static int
endpoint_link(int fd, int dir_fd, const struct sockaddr_un *address, bool create)
{
    /* Only the reaped child changes cwd/umask. The socket remains shared with
     * the owner, rooted at the held directory without a procfs pathname. */
    const struct endpoint_call call = {fd, dir_fd, address, create};
    return child_call(endpoint_child, &call);
}

static int
endpoint_stat(int dir_fd, bool view, struct stat *st)
{
    const char *name = view ? SNAG_SESSION_VIEW_ENDPOINT : SNAG_SESSION_ENDPOINT;
    if (snag_lstat_at(dir_fd, name, st) < 0) return -1;
    if (!S_ISSOCK(st->st_mode) || st->st_uid != geteuid() || (st->st_mode & 0077u))
        return snag_errno(EACCES);
    return 0;
}

#endif

static int
endpoint_connect(int dir_fd, const char *dir_path, bool view)
{
    struct sockaddr_un address;
    int fd, saved;
    if (endpoint_address(dir_fd, dir_path, view, &address) < 0) return -1;
#ifndef __ANDROID__
    struct stat st;
    if (endpoint_stat(dir_fd, view, &st) < 0) return -1;
#endif
    fd = stream_socket();
    if (fd < 0) return -1;
    /* A private local endpoint connects immediately. A full listen backlog is
     * a refusal for this attempt, not an unbounded engine-side wait. */
    if (endpoint_link(fd, dir_fd, &address, false) == 0 && snag_session_peer_verify(fd) >= 0)
        return fd;
    saved = errno;
    (void)close(fd);
    return snag_errno(saved);
}

#ifndef __ANDROID__
static int
remove_stale_endpoint(int dir_fd, const char *dir_path, bool view)
{
    struct stat before, after;
    int probe;
    if (endpoint_stat(dir_fd, view, &before) < 0) return errno == ENOENT ? 0 : -1;
    probe = endpoint_connect(dir_fd, dir_path, view);
    if (probe >= 0) {
        (void)close(probe);
        return snag_errno(EADDRINUSE);
    }
    if (errno != ECONNREFUSED) return -1;
    if (endpoint_stat(dir_fd, view, &after) < 0) return -1;
    if (before.st_dev != after.st_dev || before.st_ino != after.st_ino) return snag_errno(ESTALE);
    return snag_unlink_at(dir_fd, view ? SNAG_SESSION_VIEW_ENDPOINT : SNAG_SESSION_ENDPOINT, false);
}

#endif

static int
listener_open(struct snag_session_listener *listener, int dir_fd,
              const char *dir_path, int lock_fd, bool view)
{
    struct sockaddr_un address;
    struct stat st;
    int fd, saved;
    *listener = (struct snag_session_listener){.fd = -1, .dir_fd = -1, .view = view};
    /* The writer lock is borrowed, never duplicated or closed. Its ownership
     * is established by the session store before entering this host boundary. */
    if (lock_fd < 0 || fstat(lock_fd, &st) < 0) return snag_errno(EBADF);
    /* The workspace holds a directory lock; session owners hold a file lock. */
    if ((!S_ISREG(st.st_mode) && !(view && lock_fd == dir_fd && S_ISDIR(st.st_mode))) ||
        st.st_uid != geteuid() || (st.st_mode & 0077u)) return snag_errno(EACCES);
    if (endpoint_address(dir_fd, dir_path, view, &address) < 0) return -1;
#ifndef __ANDROID__
    if (remove_stale_endpoint(dir_fd, dir_path, view) < 0) return -1;
    listener->dir_fd = snag_dup_read(dir_fd);
    if (listener->dir_fd < 0) return -1;
    if (snag_fd_cloexec(listener->dir_fd) < 0) goto fail;
#endif
    fd = stream_socket();
    if (fd < 0) goto fail;
    listener->fd = fd;
    if (endpoint_link(fd, dir_fd, &address, true) < 0) goto fail;
#ifndef __ANDROID__
    if (endpoint_stat(dir_fd, view, &st) < 0) goto fail;
    listener->device = (uint64_t)st.st_dev;
    listener->inode = (uint64_t)st.st_ino;
#endif
    if (listen(fd, 8) < 0) goto fail;
    return 0;
fail:
    saved = errno;
    snag_session_listener_close(listener);
    return snag_errno(saved);
}

void
snag_session_listener_close(struct snag_session_listener *listener)
{
    struct stat st;
    const char *name = listener->view ? SNAG_SESSION_VIEW_ENDPOINT : SNAG_SESSION_ENDPOINT;
    if (listener->dir_fd >= 0 &&
        snag_lstat_at(listener->dir_fd, name, &st) == 0 &&
        (uint64_t)st.st_dev == listener->device && (uint64_t)st.st_ino == listener->inode)
        (void)snag_unlink_at(listener->dir_fd, name, false);
    if (listener->fd >= 0) (void)close(listener->fd);
    if (listener->dir_fd >= 0) (void)close(listener->dir_fd);
    *listener = (struct snag_session_listener){.fd = -1, .dir_fd = -1};
}

int
snag_session_listener_open(struct snag_session_listener *listener, int dir_fd,
                           const char *dir_path, int lock_fd)
{
    return listener_open(listener, dir_fd, dir_path, lock_fd, false);
}

int
snag_session_view_listen(struct snag_session_listener *listener, int dir_fd,
                         const char *dir_path, int lock_fd)
{
    return listener_open(listener, dir_fd, dir_path, lock_fd, true);
}

int
snag_session_endpoint_connect(int dir_fd, const char *dir_path)
{
    return endpoint_connect(dir_fd, dir_path, false);
}

int
snag_session_view_connect(int dir_fd, const char *dir_path)
{
    return endpoint_connect(dir_fd, dir_path, true);
}

int
snag_session_listener_accept(const struct snag_session_listener *listener)
{
    int fd = accept(listener->fd, NULL, NULL);
    if (fd < 0) return -1;
    if (stream_prepare(fd) < 0 || snag_session_peer_verify(fd) < 0) {
        int saved = errno;
        (void)close(fd);
        return snag_errno(saved);
    }
    return fd;
}

int
snag_session_inherited_channel(const char *descriptor)
{
    char *end;
    errno = 0;
    long fd = descriptor ? strtol(descriptor, &end, 10) : -1;
    if (!descriptor || *descriptor < '0' || *descriptor > '9' || errno || *end ||
        fd <= STDERR_FILENO || fd > INT_MAX)
        return -1;
    int flags = fcntl((int)fd, F_GETFL);
    if (flags < 0 || snag_fd_cloexec((int)fd) < 0 ||
        fcntl((int)fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
        snag_session_peer_verify((int)fd) <= 0) {
        (void)close((int)fd);
        return -1;
    }
    return (int)fd;
}

int
snag_session_stream_pair(int fds[2])
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) return -1;
    if (stream_prepare(pair[0]) < 0 || stream_prepare(pair[1]) < 0) {
        int saved = errno;
        (void)close(pair[0]);
        (void)close(pair[1]);
        return snag_errno(saved);
    }
    fds[0] = pair[0];
    fds[1] = pair[1];
    return 0;
}

static int
packet_read_version(int fd, struct snag_session_packet *packet,
    unsigned char family, unsigned char version, unsigned char last_type)
{
    size_t target = SNAG_SESSION_HEADER;
    for (;;) {
        if (packet->used >= SNAG_SESSION_HEADER) {
            if (packet->bytes[0] != 'S' || packet->bytes[1] != family ||
                packet->bytes[2] != version ||
                packet->bytes[3] < SNAG_SESSION_RESERVE ||
                packet->bytes[3] > last_type ||
                snag_session_packet_length(packet) > SNAG_SESSION_FRAME_MAX)
                return snag_errno(EPROTO);
            target += snag_session_packet_length(packet);
        }
        if (packet->used == target) return 1;
        if (packet->used > target) return snag_errno(EPROTO);
        ssize_t count = recv(fd, packet->bytes + packet->used, target - packet->used, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (count <= 0) return count ? -1 : snag_errno(ECONNRESET);
        packet->used += (size_t)count;
        target = SNAG_SESSION_HEADER;
    }
}

int
snag_session_packet_read(int fd, struct snag_session_packet *packet)
{
    return packet_read_version(fd, packet, 'A', 5u, SNAG_SESSION_COMMAND);
}

int
snag_session_view_packet_read(int fd, struct snag_session_packet *packet)
{
    return packet_read_version(fd, packet, 'V', 1u, 1u);
}

int
snag_session_packet_write(int fd, struct snag_session_packet *packet)
{
    if (packet->used < SNAG_SESSION_HEADER || packet->used > sizeof(packet->bytes) ||
        packet->offset > packet->used) return snag_errno(EINVAL);
    while (packet->offset < packet->used) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
#endif
        ssize_t count = send(fd, packet->bytes + packet->offset,
                             packet->used - packet->offset, flags);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (count <= 0) return count ? -1 : snag_errno(EPIPE);
        packet->offset += (size_t)count;
    }
    return 1;
}
int
snag_session_process_redraw(const struct snag_session_process *process)
{
    /* On the owned slave, tcgetpgrp also verifies the caller's controlling tty. */
    pid_t group = tcgetpgrp(process->slave);
    if (group <= 0) return snag_errno(ENOTTY);
    return group == getpgrp() ? 0 : kill(-group, SIGWINCH);
}
#else
#ifndef _WIN32
int
snag_session_inherited_channel(const char *descriptor)
{
    (void)descriptor;
    return snag_errno(ENOTSUP);
}
#endif

int
snag_session_process_redraw(const struct snag_session_process *process)
{
    (void)process;
    return snag_errno(ENOTSUP);
}

int
snag_session_launch(const char *program, const struct snag_term_host *terminal,
    const char *dotdir, const char *id, const char *name, const char *cwd,
    const char *endpoint, const char *nick, uint64_t *child)
{
    (void)program;
    (void)terminal;
    (void)dotdir;
    (void)id;
    (void)name;
    (void)cwd;
    (void)endpoint;
    (void)nick;
    (void)child;
    return snag_errno(ENOTSUP);
}

void
snag_session_launch_reap(uint64_t *child)
{
    (void)child;
}

int
snag_session_process_start(struct snag_session_process *process)
{
    *process = (struct snag_session_process){.master = -1, .slave = -1, .peer = -1};
    return snag_errno(ENOTSUP);
}

void
snag_session_process_close(struct snag_session_process *process)
{
    (void)process;
}

int
snag_session_listener_open(struct snag_session_listener *listener, int dir_fd,
                           const char *dir_path, int lock_fd)
{
    (void)dir_fd;
    (void)dir_path;
    (void)lock_fd;
    *listener = (struct snag_session_listener){.fd = -1, .dir_fd = -1};
    return snag_errno(ENOTSUP);
}

void
snag_session_listener_close(struct snag_session_listener *listener)
{
    (void)listener;
}

int
snag_session_listener_accept(const struct snag_session_listener *listener)
{
    (void)listener;
    return snag_errno(ENOTSUP);
}

int
snag_session_endpoint_connect(int dir_fd, const char *dir_path)
{
    (void)dir_fd;
    (void)dir_path;
    return snag_errno(ENOTSUP);
}

int
snag_session_peer_verify(int fd)
{
    (void)fd;
    return snag_errno(ENOTSUP);
}

int
snag_session_stream_pair(int fds[2])
{
    (void)fds;
    return snag_errno(ENOTSUP);
}

int
snag_session_packet_read(int fd, struct snag_session_packet *packet)
{
    (void)fd;
    (void)packet;
    return snag_errno(ENOTSUP);
}

int
snag_session_packet_write(int fd, struct snag_session_packet *packet)
{
    (void)fd;
    (void)packet;
    return snag_errno(ENOTSUP);
}
int
snag_session_view_listen(struct snag_session_listener *listener, int dir_fd,
                         const char *dir_path, int lock_fd)
{
    return snag_session_listener_open(listener, dir_fd, dir_path, lock_fd);
}

int
snag_session_view_connect(int dir_fd, const char *dir_path)
{
    return snag_session_endpoint_connect(dir_fd, dir_path);
}

int
snag_session_view_packet_read(int fd, struct snag_session_packet *packet)
{
    return snag_session_packet_read(fd, packet);
}
#endif /* SNAG_SESSION_NATIVE */

#ifdef SNAG_SESSION_NATIVE
static int
endpoint_status_version(int dir_fd, const char *dir_path, unsigned char version,
    unsigned char status_type, uint64_t deadline)
{
    struct snag_session_packet request = {0}, reply = {0};
    int fd = snag_session_endpoint_connect(dir_fd, dir_path);
    if (fd < 0) return -1;
    (void)snag_session_packet_set(&request, SNAG_SESSION_STATUS, NULL, 0u);
    request.bytes[2] = version;
    request.bytes[3] = status_type;
    int result = -1;
    bool verified = false;
    while (snag_monotonic_ms() < deadline) {
        int rc = snag_session_packet_write(fd, &request);
        if (rc < 0) break;
        if (rc == 1) {
            rc = verified ? 1 : snag_session_peer_verify(fd);
            if (rc < 0) break;
            if (rc == 1) {
                verified = true;
                rc = packet_read_version(fd, &reply, 'A', version, status_type);
                if (rc < 0) break;
                if (rc == 1) {
                    size_t length = snag_session_packet_length(&reply);
                    const unsigned char *data = reply.bytes + SNAG_SESSION_HEADER;
                    if (reply.bytes[3] == status_type &&
                        length == 1u && data[0] <= 1u) result = data[0];
                    /* Owners predating STATUS reject extra sockets while occupied. */
                    static const char busy[] = SNAG_SESSION_BUSY;
                    if (snag_session_packet_type(&reply) == SNAG_SESSION_ERROR &&
                        length == sizeof(busy) - 1u && !memcmp(data, busy, length)) result = 1;
                    break;
                }
            }
        }
        uint64_t now = snag_monotonic_ms();
        if (now >= deadline) break;
        struct pollfd pollfd = {fd, request.offset < request.used ? POLLOUT : POLLIN, 0};
        if (poll(&pollfd, 1u, (int)(deadline - now)) < 0 && errno != EINTR) break;
    }
    (void)close(fd);
    return result;
}
#endif /* SNAG_SESSION_NATIVE */

int
snag_session_endpoint_status(int dir_fd, const char *dir_path)
{
#ifdef SNAG_SESSION_NATIVE
    /* Listing spans binary upgrades. Only the read-only status exchange uses
     * old wire versions; attachment and input retain strict current framing.
     * One deadline bounds all attempts, including a stopped owner. */
    static const unsigned char versions[][2] = {
        {5u, SNAG_SESSION_STATUS}, {4u, 19u}, {3u, 15u}, {2u, 14u}};
    uint64_t deadline = snag_monotonic_ms() + 1000u;
    for (size_t i = 0u; i < sizeof(versions) / sizeof(versions[0]); ++i) {
        if (snag_monotonic_ms() >= deadline) break;
        int result = endpoint_status_version(dir_fd, dir_path, versions[i][0],
            versions[i][1], deadline);
        if (result >= 0) return result;
    }
    return -1;
#else
    (void)dir_fd;
    (void)dir_path;
    return snag_errno(ENOTSUP);
#endif
}

int
snag_session_view_packet_set(struct snag_session_packet *packet, const void *data, size_t len)
{
    int rc = snag_session_packet_set(packet, SNAG_SESSION_RESERVE, data, len);
    if (!rc) {
        packet->bytes[1] = 'V';
        packet->bytes[2] = 1u;
    }
    return rc;
}
