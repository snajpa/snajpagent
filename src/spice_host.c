/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice.h"
#include "convert.h"
#include "media.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Static executables cannot dlopen the host's GLib. Each connection owns a
 * private interpreter, its GLib loop and a pair of pipes. Neither guest data
 * nor tool arguments are appended to the program or sent on the command line. */
static const char script[] = {
#include "../build/spice.py.inc"
    0
};

void
snag_spice_poll(void)
{
    /* The worker dispatches SPICE independently, including between turns. */
}

static bool
transfer(struct snag_spice *s, bool send, void *bytes, size_t length, uint64_t start)
{
    unsigned char *p = bytes;
    struct snag_child_event events[] = {
        {&s->worker, send ? 2u : 0u, send ? SNAG_CHILD_WRITE : SNAG_CHILD_READ, 0},
        {&s->worker, 1, SNAG_CHILD_READ, 0}};
    while (length) {
        if (snag_monotonic_ms() - start >= s->owner->session.max_wait_ms) return false;
        ssize_t n = send ? snag_child_write(&s->worker, p, length) :
                           snag_child_read(&s->worker, 0, p, length);
        if (n > 0) {
            p += n;
            length -= (size_t)n;
            continue;
        }
        if (!n || (errno != EAGAIN && errno != EINTR)) return false;
        if (snag_spice_wait(s, 0)) return false;
        if (snag_child_wait(events, 2, SNAG_WAKE_INVALID, 10) < 0 && errno != EINTR)
            return false;
        if (events[1].revents) {
            unsigned char discard[4096];
            (void)snag_child_read(&s->worker, 1, discard, sizeof(discard));
        }
    }
    return true;
}

/* Same-host, native-endian words. Only frame requests can return pixel bytes.
 * Check the dimensions before allocating or touching the surface. */
static bool
request(struct snag_spice *s, char op, unsigned int a, unsigned int b, unsigned int c,
    const char *path, struct spice_surface *out)
{
    uint32_t msg[] = {(unsigned int)op, a, b, c, path ? (uint32_t)strlen(path) : 0};
    uint64_t start = snag_monotonic_ms();
    if (s->lost || !transfer(s, true, msg, sizeof(msg), start) ||
        (path && !transfer(s, true, (void *)path, msg[4], start)) ||
        !transfer(s, false, msg, sizeof(msg), start)) goto failed;
    unsigned int flags = msg[0];
    s->ready = (flags & 2u) != 0;
    s->absolute = (flags & 4u) != 0;
    s->webdav = (flags & 8u) != 0;
    s->port = (flags & 16u) != 0;
    if (!(flags & 32u)) {
        free(s->iso);
        s->iso = NULL;
    }
    if (!(flags & 64u)) {
        free(s->folder);
        s->folder = NULL;
        s->writable = false;
    }
    if (flags & 128u) {
        free(s->rgb);
        s->rgb = NULL;
    }
    s->slots = (int)msg[1];
    if (msg[2]) {
        if (!out || msg[2] > INT_MAX / 4 || msg[4] < msg[2] * 4u || !msg[3] ||
            msg[3] > SNAG_MEDIA_FILE_MAX / msg[4]) goto failed;
        size_t bytes = (size_t)msg[3] * msg[4];
        if (snag_buf_reserve(&s->pixels, bytes) < 0 ||
            !transfer(s, false, s->pixels.data, bytes, start)) goto failed;
        s->dirty = (struct rect){0, 0, (int)msg[2], (int)msg[3]};
        *out = (struct spice_surface){(int)msg[2], (int)msg[3], (int)msg[4], s->pixels.data};
    }
    return (flags & 1u) && (!out || msg[2]);
failed:
    s->lost = true;
    return false;
}

void
snag_spice_release(struct snag_spice *s)
{
    snag_child_free(&s->worker);
    snag_buf_free(&s->pixels);
}

const char *
snag_spice_open(struct snag_spice *s)
{
    char *python = snag_find_program("python3");
    if (!python) return "SPICE requires Python 3 and the spice-client-glib runtime on this host.";
    const char *argv[] = {python, "-I", "-S", "-B", "-c", script, NULL};
    snag_child_init(&s->worker);
    snag_buf_init(&s->pixels, SNAG_MEDIA_FILE_MAX);
    int rc = snag_child_spawn_host(&s->worker, argv);
    free(python);
    if (rc < 0 || !request(s, 'C', 0, 0, 0, s->path, NULL)) {
        snag_spice_release(s);
        return "SPICE worker unavailable. Check Python 3, spice-client-glib 0.39+ and the socket.";
    }
    return NULL;
}

void
snag_spice_state(struct snag_spice *s)
{
    (void)request(s, 'S', 0, 0, 0, NULL, NULL);
}

bool
snag_spice_primary(struct snag_spice *s, struct spice_surface *out, bool full)
{
    /* A multi-client watch may have sampled a different, older candidate. */
    return request(s, 'D', full || s->dirty.right, 0, 0, NULL, out);
}

void
snag_spice_key(struct snag_spice *s, unsigned int code, unsigned int mask)
{
    (void)request(s, 'K', code, mask, 0, NULL, NULL);
}

void
snag_spice_pointer(struct snag_spice *s, int x, int y, int button)
{
    (void)request(s, 'P', x, y, button, NULL, NULL);
}

bool
snag_spice_flush(struct snag_spice *s, uint64_t start)
{
    return snag_monotonic_ms() - start < s->owner->session.max_wait_ms &&
        request(s, 'F', 0, 0, 0, NULL, NULL);
}

bool
snag_spice_folder(struct snag_spice *s, const char *path, bool writable)
{
    return request(s, 'W', writable, 0, 0, path, NULL);
}

bool
snag_spice_cd(struct snag_spice *s, const char *path)
{
    return request(s, 'U', 0, 0, 0, path, NULL);
}
