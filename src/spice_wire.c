/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"
#include "media.h"
#include "net.h"

#include <errno.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/version.h>
#include <stdlib.h>
#include <string.h>

/* SPICE 2.2, local socket, one primary display and one virtual CD. Each
 * advertised channel uses its own nonblocking connection to the same socket.
 * Nothing in a server message is ever used as an address or a host path. */
enum channel_kind { MAIN = 1, DISPLAY = 2, INPUTS = 3, USB = 9, DAV = 11 };
enum phase { LINK_HEADER, LINK_REPLY, AUTH_RESULT, HEADER, BODY };
struct channel {
    enum channel_kind kind;
    enum phase phase;
    snag_socket fd;
    bool connecting;
    uint16_t type;
    uint32_t window, left;
    struct snag_buf in, out;
    size_t need, sent;
};

struct spice_link {
    struct channel main, display, inputs, usb, dav;
    uint32_t id;
};

static bool
message(struct channel *c, uint16_t type, const void *body, size_t n)
{
    unsigned char header[6];
    if (n > UINT32_MAX || c->fd == SNAG_SOCKET_INVALID) return false;
    spice_put16(header, type);
    spice_put32(header + 2, (uint32_t)n);
    return snag_buf_append(&c->out, header, sizeof(header)) == 0 &&
        (!n || snag_buf_append(&c->out, body, n) == 0);
}

static bool
open_channel(struct snag_spice *s, struct channel *c, enum channel_kind kind, unsigned char id)
{
#ifdef _WIN32
    /* Windows 10's AF_UNIX address is also usable with older SDK headers. */
    struct {
        unsigned short sun_family;
        char sun_path[108];
    } addr = {0};
#else
    struct sockaddr_un addr = {0};
#endif
    struct sockaddr_in local = {0};
    const struct sockaddr *target;
    size_t size;
    if (s->tcp_port) {
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        local.sin_port = htons(s->tcp_port);
        target = (const struct sockaddr *)&local;
        size = sizeof(local);
    } else {
        addr.sun_family = AF_UNIX;
        if (!snag_strcpy(addr.sun_path, sizeof(addr.sun_path), s->path)) return false;
        target = (const struct sockaddr *)&addr;
        size = sizeof(addr);
    }
    c->kind = kind;
    c->fd = snag_socket_open(target->sa_family, SOCK_STREAM, 0);
    if (c->fd == SNAG_SOCKET_INVALID) return false;
    if (snag_socket_connect(c->fd, target, size) < 0) {
        if (errno != EINPROGRESS) return false;
        c->connecting = true;
    }
    /* Link message: one common and one channel capability word. Request
     * auth selection, SPICE ticket auth and the six-byte mini header. */
    unsigned char hello[42] = {'R', 'E', 'D', 'Q'};
    spice_put32(hello + 4, 2);
    spice_put32(hello + 8, 2);
    spice_put32(hello + 12, 26);
    spice_put32(hello + 16, s->link->id);
    hello[20] = (unsigned char)kind;
    hello[21] = id;
    spice_put32(hello + 22, 1);
    spice_put32(hello + 26, 1);
    spice_put32(hello + 30, 18);
    spice_put32(hello + 34, 11);
    if (kind == DISPLAY) spice_put32(hello + 38, 1u << 6);
    c->need = 16;
    c->in.max = c->out.max = SNAG_MEDIA_FILE_MAX;
    return snag_buf_append(&c->out, hello, sizeof(hello)) == 0;
}

static int
random_bytes(void *unused, unsigned char *p, size_t len)
{
    (void)unused;
    return snag_random_bytes(p, len);
}

/* As with spice-gtk, even a ticketless local server expects the encrypted
 * empty, NUL-terminated ticket. Use the SPICE-defined RSA-OAEP parameters. */
static bool
send_ticket(struct channel *c, const unsigned char *p, size_t n)
{
    if (n < 178 || spice_get32(p) != 0) return false;
    uint32_t common = spice_get32(p + 166), extra = spice_get32(p + 170);
    uint32_t offset = spice_get32(p + 174);
    if (offset < 178 || offset > n || !common ||
        (uint64_t)common + extra > (n - offset) / 4 || (spice_get32(p + offset) & 11) != 11)
        return false;
    unsigned char auth[4 + 128] = {1};
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    bool ok = mbedtls_pk_parse_public_key(&pk, p + 4, 162) == 0 &&
        mbedtls_pk_get_type(&pk) == MBEDTLS_PK_RSA && mbedtls_pk_get_bitlen(&pk) == 1024;
    if (ok) {
        mbedtls_rsa_context *rsa = mbedtls_pk_rsa(pk);
        mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
        const unsigned char empty = 0;
        ok = mbedtls_rsa_rsaes_oaep_encrypt(rsa, random_bytes, NULL,
#if MBEDTLS_VERSION_MAJOR < 3
            MBEDTLS_RSA_PUBLIC,
#endif
            NULL, 0, 1, &empty, auth + 4) == 0;
    }
    mbedtls_pk_free(&pk);
    return ok && snag_buf_append(&c->out, auth, sizeof(auth)) == 0;
}

static bool
connected(struct snag_spice *s, struct channel *c)
{
    if (c->kind == USB) {
        s->slots = 1;
        return spice_usb_start(s);
    }
    if (c->kind != DISPLAY) return true;
    /* Request raw updates before INIT: INIT itself triggers the first image.
     * Zero-sized pixmap cache and dictionary, no streaming codec or GL caps. */
    const unsigned char off = 1, init[14] = {0};
    return message(c, 103, &off, 1) && message(c, 101, init, sizeof(init));
}

static bool
attach(struct snag_spice *s, const unsigned char *p, size_t n)
{
    struct spice_link *link = s->link;
    if (!link->id || n < 4 || (n - 4) % 2 || spice_get32(p) != (n - 4) / 2) return false;
    for (size_t i = 4; i < n; i += 2) {
        struct channel *c;
        unsigned char id = p[i + 1];
        switch (p[i]) {
        case INPUTS: c = &link->inputs; break;
        case DISPLAY: c = &link->display; break;
        case USB: c = &link->usb; break;
        case DAV:
            if (!spice_dav_available()) continue;
            c = &link->dav;
            break;
        default: continue;
        }
        if (id && p[i] != USB && p[i] != DAV) continue;
        if (!c->kind && !open_channel(s, c, p[i], id)) return false;
    }
    return true;
}

static bool
mouse_mode(struct snag_spice *s, unsigned int modes, unsigned int current)
{
    const unsigned char client[] = {2, 0};
    s->absolute = current == 2;
    return s->absolute || !(modes & 2) || message(&s->link->main, 105, client, 2);
}

static bool
main_message(struct snag_spice *s, unsigned int type, const unsigned char *p, size_t n)
{
    switch (type) {
    case 103: /* MAIN_INIT */
        if (n < 32 || s->link->id) return false;
        s->link->id = spice_get32(p);
        return s->link->id && mouse_mode(s, spice_get32(p + 8), spice_get32(p + 12)) &&
            message(&s->link->main, 104, NULL, 0);
    case 104: return attach(s, p, n);
    case 105:
        return n == 4 && mouse_mode(s, spice_get16(p), spice_get16(p + 2));
    default: return true;
    }
}

bool
spice_usb_send(struct snag_spice *s, const void *data, size_t len)
{
    const unsigned char *p = data;
    /* A large bulk read spans multiple spicevmc data messages. */
    while (len) {
        size_t n = len > 32768 ? 32768 : len;
        if (!message(&s->link->usb, 101, p, n)) return false;
        len -= n;
        p += n;
    }
    return true;
}

bool
spice_dav_send(struct snag_spice *s, const void *data, size_t len)
{
    return message(&s->link->dav, 101, data, len);
}

static bool
dav_message(struct snag_spice *s, unsigned int type, const unsigned char *p, size_t n)
{
    static const char name[] = "org.spice-space.webdav.0";
    if (type == 201) { /* PORT_INIT */
        if (s->webdav || n != 9 + sizeof(name) || spice_get32(p) != sizeof(name) ||
            spice_get32(p + 4) != 9 || memcmp(p + 9, name, sizeof(name))) return false;
        s->webdav = true;
        s->port = p[8] != 0;
        return true;
    }
    if (!s->webdav) return false;
    if (type == 101) return s->port && spice_dav_data(s, p, n);
    if (type != 202 || n != 1) return false;
    if (*p == 0) s->port = true;
    if (*p == 1) {
        s->port = false;
        spice_dav_free(s);
        free(s->folder);
        s->folder = NULL;
        s->writable = false;
    }
    return true;
}

static bool
dispatch(struct snag_spice *s, struct channel *c, unsigned int type, const unsigned char *p,
    size_t n)
{
    switch (type) {
    case 3: /* SET_ACK */
        if (n != 8) return false;
        c->window = c->left = spice_get32(p + 4);
        return message(c, 1, p, 4);
    case 4: return n >= 12 && message(c, 3, p, 12); /* PING */
    case 5: /* WAIT_FOR_CHANNELS */
    case 7: return true; /* NOTIFY */
    }
    if (type < 101) return false;
    switch (c->kind) {
    case MAIN: return main_message(s, type, p, n);
    case DISPLAY: return spice_display_message(s, type, p, n);
    case INPUTS:
        if (type == 101 && n == 2) s->ready = true;
        return s->ready;
    case USB: return type == 101 && spice_usb_data(s, p, n);
    case DAV: return dav_message(s, type, p, n);
    }
    return false;
}

static bool
advance(struct snag_spice *s, struct channel *c)
{
    const unsigned char *p = c->in.data;
    size_t n = c->in.len;
    snag_buf_reset(&c->in);
    switch (c->phase) {
    case LINK_HEADER:
        if (memcmp(p, "REDQ", 4) || spice_get32(p + 4) != 2) return false;
        c->need = spice_get32(p + 12);
        c->phase = LINK_REPLY;
        return c->need >= 178 && c->need <= c->in.max;
    case LINK_REPLY:
        c->need = 4;
        c->phase = AUTH_RESULT;
        return send_ticket(c, p, n);
    case AUTH_RESULT:
        if (spice_get32(p) != 0 || !connected(s, c)) return false;
        break;
    case HEADER:
        c->type = spice_get16(p);
        c->need = spice_get32(p + 2);
        c->phase = BODY;
        if (c->need) return c->need <= c->in.max;
        n = 0;
        /* FALLTHROUGH */
    case BODY:
        if (c->left && !--c->left) {
            c->left = c->window;
            if (!message(c, 2, NULL, 0)) return false;
        }
        if (!dispatch(s, c, c->type, p, n)) return false;
        break;
    }
    c->phase = HEADER;
    c->need = 6;
    return true;
}

static bool
pending(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static bool
drain(struct channel *c)
{
    if (c->sent == c->out.len) return true;
    ssize_t n = snag_socket_send(c->fd, c->out.data + c->sent, c->out.len - c->sent);
    if (n < 0) return pending();
    if (!n) return false;
    c->sent += (size_t)n;
    if (c->sent == c->out.len) {
        c->sent = 0;
        snag_buf_reset(&c->out);
    }
    return true;
}

static bool
poll_channel(struct snag_spice *s, struct channel *c)
{
    if (!c->kind) return true;
    if (c->connecting) {
        snag_socket_event e = {.fd = c->fd, .events = SNAG_NET_WRITE};
        int rc = snag_socket_poll(&e, 1, 0);
        if (rc < 0) return pending();
        if (rc == 0) return true;
        if (snag_socket_connected(c->fd) < 0) return false;
        c->connecting = false;
    }
    if (!drain(c)) return false;
    /* Bound work per visit, not the number of frames: a continuous display
     * or port stream must not starve input, other consoles or interrupts. */
    for (int i = 0; i < 128; ++i) {
        size_t room = c->need - c->in.len;
        if (room > 65536) room = 65536;
        if (snag_buf_reserve(&c->in, room) < 0) return false;
        ssize_t got = snag_socket_recv(c->fd, c->in.data + c->in.len, room);
        if (got < 0 && pending()) break;
        if (got <= 0) return false;
        c->in.len += (size_t)got;
        if (c->in.len == c->need && !advance(s, c)) return false;
    }
    if (c->kind == DAV && s->port && !c->out.len && !spice_dav_poll(s)) return false;
    return drain(c);
}

void
snag_spice_poll(struct snag_spice *s)
{
    for (; s; s = s->next) {
        if (s->lost) continue;
        struct spice_link *link = s->link;
        s->lost = !poll_channel(s, &link->main) || !poll_channel(s, &link->inputs) ||
            !poll_channel(s, &link->usb) || !poll_channel(s, &link->dav) ||
            !poll_channel(s, &link->display);
    }
}

static void
close_channel(struct channel *c)
{
    if (c->kind && c->fd != SNAG_SOCKET_INVALID) (void)snag_socket_close(c->fd);
    snag_buf_free(&c->in);
    snag_buf_free(&c->out);
}

void
snag_spice_release(struct snag_spice *s)
{
    struct spice_link *link = s->link;
    close_channel(&link->inputs);
    close_channel(&link->display);
    close_channel(&link->usb);
    close_channel(&link->dav);
    close_channel(&link->main);
    spice_display_free(s);
    spice_usb_free(s);
    spice_dav_free(s);
    free(link);
}

const char *
snag_spice_open(struct snag_spice *s)
{
    s->link = calloc(1, sizeof(*s->link));
    if (!s->link) return "Out of memory opening SPICE.";
    if (open_channel(s, &s->link->main, MAIN, 0)) return NULL;
    snag_spice_release(s);
    if (s->tcp_port) return "Unable to connect to the local SPICE port.";
    return "Unable to open the SPICE Unix socket. Check the path and permissions.";
}

static void
key_event(struct snag_spice *s, unsigned int code, bool down)
{
    unsigned char key[4] = {0};
    if (code > 255) key[0] = 0xe0;
    key[code > 255] = (unsigned char)(code | (down ? 0 : 0x80));
    if (!message(&s->link->inputs, down ? 101 : 102, key, 4)) s->lost = true;
}

void
snag_spice_key(struct snag_spice *s, unsigned int code, unsigned int mask)
{
    static const unsigned int mods[] = {29, 42, 56, 0x15b};
    for (unsigned int i = 0; i < 4; i++) {
        if (mask & (1u << i)) key_event(s, mods[i], true);
    }
    key_event(s, code, true);
    key_event(s, code, false);
    for (unsigned int i = 4; i > 0; i--) {
        if (mask & (1u << (i - 1))) key_event(s, mods[i - 1], false);
    }
}

void
snag_spice_pointer(struct snag_spice *s, int x, int y, int button)
{
    struct channel *inputs = &s->link->inputs;
    unsigned char position[11] = {0}, click[3] = {(unsigned char)button};
    spice_put32(position, (uint32_t)x);
    spice_put32(position + 4, (uint32_t)y);
    if (!message(inputs, 112, position, sizeof(position))) s->lost = true;
    if (!button || s->lost) return;
    /* SPICE reports the complete button state after each transition. */
    click[1] = (unsigned char)(1u << (button - 1));
    if (!message(inputs, 113, click, sizeof(click))) s->lost = true;
    click[1] = 0;
    if (!message(inputs, 114, click, sizeof(click))) s->lost = true;
}

bool
snag_spice_flush(struct snag_spice *s, uint64_t start)
{
    while (!s->lost) {
        snag_spice_poll(s->owner->spice);
        if (s->lost || !s->link->inputs.out.len) return !s->lost;
        if (snag_monotonic_ms() - start >= s->owner->session.max_wait_ms ||
            snag_spice_wait(s, 5u)) break;
    }
    return false;
}
