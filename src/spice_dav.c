/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"
#include "fs.h"

#include <fcntl.h>

#if defined(_WIN32) || (defined(AT_SYMLINK_NOFOLLOW) && defined(AT_REMOVEDIR) && \
    defined(O_DIRECTORY) && defined(O_NOFOLLOW) && defined(O_CLOEXEC) && \
    (!defined(__APPLE__) || __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ >= 101000))

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The wire length is uint16_t. Smaller output quanta interleave with console I/O.
 * Bound incomplete HTTP headers and the number of open request files/dirs. */
#define SNAG_DAV_MUX_HEADER 10u
#define SNAG_DAV_BLOCK (16u * 1024u)
#define SNAG_DAV_HEADER 8192u
#define SNAG_DAV_PATH 4096u
#define SNAG_DAV_CLIENTS 32u
#define SNAG_DAV_STAGE ".08632-"

/* One HTTP request per logical connection. spice-webdavd multiplexes local
 * TCP connections as (64-bit opaque ID, 16-bit length, bytes), all LE. */
enum dav_phase {
    DAV_REQUEST, DAV_BODY, DAV_REPLY, DAV_FILE, DAV_LIST, DAV_EOF
};

enum dav_chunk {
    DAV_CHUNK_SIZE, DAV_CHUNK_BYTES, DAV_CHUNK_CRLF, DAV_CHUNK_END
};

enum dav_method {
    DAV_UNKNOWN, DAV_OPTIONS, DAV_PROPFIND, DAV_GET, DAV_HEAD,
    DAV_PUT, DAV_MKCOL, DAV_DELETE, DAV_MOVE
};

struct dav_request {
    const char *target, *host, *destination, *depth, *overwrite;
    enum dav_method method;
    uint64_t length;
    bool length_present, chunked, expect, http10, create_only, conditional;
};

struct dav_client {
    uint64_t id;
    enum dav_phase phase;
    enum dav_chunk chunk;
    int fd, parent, staging, status;
    enum dav_method method;
    struct snag_directory *dir;
    uint64_t bytes;
    bool expect, chunked, http10, create_only, children;
    size_t header_len;
    char header[SNAG_DAV_HEADER + 1u];
    char path[SNAG_DAV_PATH];
    char stage[sizeof(SNAG_DAV_STAGE) + SNAG_ID_HEX_LEN];
    snag_file_info info;
    size_t line_len;
    char line[2u * sizeof(uint64_t) + 2u];
};

struct spice_dav {
    int root;
    uint64_t device;
    struct dav_client *clients[SNAG_DAV_CLIENTS];
    size_t next, used;
    bool drop_frame;
    unsigned char frame[SNAG_DAV_MUX_HEADER + UINT16_MAX];
};

bool
spice_dav_available(void)
{
    return true;
}

static void
client_files_close(struct dav_client *c)
{
    if (c->dir) {
        snag_directory_close(c->dir);
        c->fd = -1;
        c->dir = NULL;
    }
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (c->staging >= 0) {
        if (*c->stage) snag_unlink_at(c->staging, c->stage, false);
        *c->stage = '\0';
        close(c->staging);
        c->staging = -1;
    }
    if (c->parent >= 0) {
        close(c->parent);
        c->parent = -1;
    }
}

static void
client_close(struct dav_client **slot)
{
    if (!*slot) return;
    client_files_close(*slot);
    free(*slot);
    *slot = NULL;
}

void
spice_dav_free(struct snag_spice *s)
{
    struct spice_dav *d = s->dav;
    if (d) {
        for (size_t i = 0; i < SNAG_DAV_CLIENTS; ++i)
            client_close(&d->clients[i]);
        if (d->root >= 0) close(d->root);
        free(d);
        s->dav = NULL;
    }
    s->writable = false;
}

static struct spice_dav *
dav_state(struct snag_spice *s)
{
    if (!s->dav) {
        s->dav = calloc(1, sizeof(*s->dav));
        if (s->dav) s->dav->root = -1;
    }
    return s->dav;
}

static int
hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool
public_name(const char *p, size_t n)
{
#ifdef _WIN32
    /* No drive letters, alternate streams, DOS short aliases or trimmed
     * components. A guest name must always denote a single relative entry. */
    if (!n || p[n - 1] == '.' || p[n - 1] == ' ' || memchr(p, ':', n) ||
        memchr(p, '~', n)) return false;
#endif
    return n && !(n == 1 && p[0] == '.') && !(n == 2 && !memcmp(p, "..", 2)) &&
        !(n >= sizeof(SNAG_DAV_STAGE) - 1u &&
          !memcmp(p, SNAG_DAV_STAGE, sizeof(SNAG_DAV_STAGE) - 1u));
}

/* Use one decoder for paths and MOVE destinations. Reject escaped separators,
 * controls and dot components, then never interpret the decoded name again. */
static bool
decode_path(const char *uri, char path[SNAG_DAV_PATH])
{
    if (*uri++ != '/') return false;
    size_t n = 0, component = 0;
    for (; *uri; ++uri) {
        unsigned char ch = (unsigned char)*uri;
        if (ch == '/') {
            if (!public_name(path + component, n - component)) return false;
            if (!uri[1]) break;
            component = n + 1u;
        } else if (ch == '%') {
            if (!uri[1] || !uri[2]) return false;
            int a = hex_digit((unsigned char)uri[1]);
            int b = hex_digit((unsigned char)uri[2]);
            if (a < 0 || b < 0) return false;
            ch = (unsigned char)(a * 16 + b);
            if (ch == '/') return false;
            uri += 2;
        } else if (ch == '?' || ch == '#') {
            return false;
        }
        if (ch < 32 || ch == 127 || ch == '\\' || n >= SNAG_DAV_PATH - 1u) return false;
        path[n++] = (char)ch;
    }
    if (n && !public_name(path + component, n - component)) return false;
    path[n] = '\0';
    return true;
}

/* The operator's canonical absolute path also gets a fresh no-follow walk;
 * the tool's earlier validation alone would leave a check/open race. */
static int
share_root(const char *path)
{
    size_t root = snag_path_root_len(path);
    char first[SNAG_DAV_PATH];
    if (!root || root >= sizeof(first) || !path[root]) return -1;
    memcpy(first, path, root);
    first[root] = 0;
    int fd = snag_open_read(first, true);
    path += root - 1u;
    while (fd >= 0 && *++path) {
        size_t n = strcspn(path, "/");
        char name[SNAG_DAV_PATH];
        int next = -1;
        if (n < sizeof(name) && public_name(path, n) && (path[n] == '\0' || path[n + 1])) {
            memcpy(name, path, n);
            name[n] = '\0';
            next = snag_open_read_at(fd, name, true);
        }
        close(fd);
        fd = next;
        path += n;
        if (!*path) break;
    }
    return fd;
}

bool
snag_spice_folder(struct snag_spice *s, const char *path, bool writable)
{
    if (!path) {
        struct spice_dav *d = s->dav;
        if (d) {
            if (d->root >= 0) close(d->root);
            d->root = -1;
            d->drop_frame = d->used != 0;
            for (size_t i = 0; i < SNAG_DAV_CLIENTS; ++i) {
                struct dav_client *c = d->clients[i];
                if (!c) continue;
                client_files_close(c);
                /* Revoke before sending anything else from the old share. */
                if (c->phase >= DAV_FILE) {
                    c->phase = DAV_EOF;
                } else {
                    c->phase = DAV_REPLY;
                    c->status = 403;
                    c->expect = false;
                }
            }
        }
        s->writable = false;
        return true;
    }

    if (!s->webdav || (s->dav && s->dav->root >= 0)) return false;
    int fd = share_root(path);
    if (fd < 0) return false;
    struct spice_dav *d = dav_state(s);
    snag_file_info st;
    if (!d || snag_fstat(fd, &st) < 0) {
        close(fd);
        return false;
    }
    /* Do not promote partially buffered traffic from before the offer. */
    d->drop_frame = d->used != 0;
    d->root = fd;
    d->device = st.st_dev;
    s->writable = writable;
    return true;
}

/* Resolve checked path components relative to the pinned directory, never
 * relative to the owner's cwd. The caller owns parent; name points into path. */
static int
path_parent(const struct spice_dav *d, const char *path, const char **name)
{
    int fd = snag_open_read_at(d->root, ".", true);
    while (fd >= 0) {
        size_t n = strcspn(path, "/");
        if (!path[n]) {
            *name = *path ? path : ".";
            return fd;
        }
        char part[SNAG_DAV_PATH];
        memcpy(part, path, n);
        part[n] = '\0';
        int next = snag_open_read_at(fd, part, true);
        int saved = errno;
        close(fd);
        fd = next;
        errno = saved;
        if (fd >= 0) {
            snag_file_info st;
            if (snag_fstat(fd, &st) < 0 || (uint64_t)st.st_dev != d->device) {
                close(fd);
                errno = EACCES;
                return -1;
            }
        }
        path += n + 1u;
    }
    return -1;
}

/* Reject special files, symlinks, other filesystems and names that link to a
 * regular inode also accessible under another name (possibly outside share). */
static int
entry_stat(const struct spice_dav *d, int parent, const char *name, snag_file_info *st)
{
    if (!strcmp(name, ".")) return snag_fstat(parent, st);
    if (snag_lstat_at(parent, name, st) < 0) return -1;
    if ((uint64_t)st->st_dev == d->device && (S_ISDIR(st->st_mode) ||
        (S_ISREG(st->st_mode) && st->st_nlink == 1 && st->st_size >= 0))) return 0;
    errno = EACCES;
    return -1;
}

static int
path_status(int error)
{
    switch (error) {
    case ENOENT:
    case ENOTDIR:
    case ELOOP:
        return 404;
    case ENAMETOOLONG:
        return 414;
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
        return 507;
    case EEXIST:
    case ENOTEMPTY:
    case EISDIR:
    case EXDEV:
        return 409;
    default:
        return 403;
    }
}

static void
reply_status(struct dav_client *c, int status)
{
    c->status = status;
    c->expect = false;
    c->phase = DAV_REPLY;
    if (status >= 400) client_files_close(c);
}

static bool
ascii_alnum(unsigned char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= '0' && ch <= '9');
}

static bool
ascii_token(unsigned char ch)
{
    return ch && (ascii_alnum(ch) || strchr("!#$%&'*+-.^_`|~", ch));
}

static enum dav_method
http_method(const char *s)
{
    static const char *const names[] = {
        "OPTIONS", "PROPFIND", "GET", "HEAD", "PUT", "MKCOL", "DELETE", "MOVE"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        if (!strcmp(s, names[i])) return (enum dav_method)(DAV_OPTIONS + i);
    }
    return DAV_UNKNOWN;
}

static bool
unsigned_number(const char *s, unsigned int base, uint64_t *value)
{
    if (!*s) return false;
    *value = 0;
    for (; *s; ++s) {
        int digit = hex_digit((unsigned char)*s);
        if (digit < 0 || (unsigned int)digit >= base ||
            *value > (UINT64_MAX - (unsigned int)digit) / base) return false;
        *value = *value * base + (unsigned int)digit;
    }
    return true;
}

static bool
header_value(const char **slot, const char *value)
{
    if (*slot || !*value) return false;
    *slot = value;
    return true;
}

static int
http_header(struct dav_request *r, char *line)
{
    char *value = strchr(line, ':');
    if (!value || value == line) return 400;
    *value++ = '\0';
    for (const char *p = line; *p; ++p) {
        if (!ascii_token((unsigned char)*p)) return 400;
    }
    while (*value == ' ' || *value == '\t') ++value;
    char *end = value + strlen(value);
    while (end > value && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        if ((*p < 32 && *p != '\t') || *p == 127) return 400;
    }

    if (!strcasecmp(line, "Content-Length")) {
        if (r->length_present || !unsigned_number(value, 10, &r->length)) return 400;
        r->length_present = true;
        if (r->length > INT64_MAX) return 413;
    } else if (!strcasecmp(line, "Transfer-Encoding")) {
        if (r->chunked || strcasecmp(value, "chunked")) return 400;
        r->chunked = true;
    } else if (!strcasecmp(line, "Expect")) {
        if (r->expect || strcasecmp(value, "100-continue")) return 417;
        r->expect = true;
    } else if (!strcasecmp(line, "Host")) {
        if (!header_value(&r->host, value)) return 400;
    } else if (!strcasecmp(line, "Depth")) {
        if (!header_value(&r->depth, value)) return 400;
    } else if (!strcasecmp(line, "Destination")) {
        if (!header_value(&r->destination, value)) return 400;
    } else if (!strcasecmp(line, "Overwrite")) {
        if (!header_value(&r->overwrite, value)) return 400;
    } else if (!strcasecmp(line, "If-None-Match") && !strcmp(value, "*")) {
        if (r->create_only) return 400;
        r->create_only = true;
    } else if (!strcasecmp(line, "If") || !strcasecmp(line, "If-Match") ||
        !strcasecmp(line, "If-None-Match") || !strcasecmp(line, "If-Unmodified-Since")) {
        /* A precondition we don't implement must never authorize a mutation. */
        r->conditional = true;
    }
    return 0;
}

static int
http_request(char *text, struct dav_request *r)
{
    char *line = strstr(text, "\r\n");
    if (!line) return 400;
    *line = '\0';
    line += 2;
    char *target = strchr(text, ' ');
    if (!target || target == text) return 400;
    *target++ = '\0';
    for (const char *p = text; *p; ++p) {
        if (!ascii_token((unsigned char)*p)) return 400;
    }
    char *version = strchr(target, ' ');
    if (!version || version == target) return 400;
    *version++ = '\0';
    r->http10 = !strcmp(version, "HTTP/1.0");
    if (!r->http10 && strcmp(version, "HTTP/1.1")) return 505;
    r->method = http_method(text);
    r->target = target;

    while (strcmp(line, "\r\n")) {
        char *end = strstr(line, "\r\n");
        if (!end || end == line) return 400;
        *end = '\0';
        int status = http_header(r, line);
        if (status) return status;
        line = end + 2;
    }
    if (r->chunked && (r->length_present || r->http10)) return 400;
    return 0;
}

static bool
same_entry(const snag_file_info *a, const snag_file_info *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int
open_entry(const struct spice_dav *d, const char *path, snag_file_info *st)
{
    const char *name;
    int parent = path_parent(d, path, &name);
    if (parent < 0) return -1;
    snag_file_info expected;
    int fd = -1;
    if (!entry_stat(d, parent, name, &expected)) {
        fd = snag_open_read_at(parent, name, S_ISDIR(expected.st_mode));
        if (fd >= 0 && (snag_fstat(fd, st) < 0 || !same_entry(st, &expected) ||
            (S_ISREG(st->st_mode) && (st->st_nlink != 1 || st->st_size < 0)))) {
            close(fd);
            fd = -1;
            errno = EACCES;
        }
    }
    int saved = errno;
    close(parent);
    errno = saved;
    return fd;
}

static int
download(const struct spice_dav *d, struct dav_client *c, const struct dav_request *r)
{
    c->fd = open_entry(d, c->path, &c->info);
    if (c->fd < 0) return path_status(errno);
    if (r->method != DAV_PROPFIND) {
        if (!S_ISREG(c->info.st_mode)) return 405;
        if (r->create_only) return 304;
        c->bytes = (uint64_t)c->info.st_size;
        return 200;
    }

    /* Listings are streamed with HTTP/1.1 chunk framing, one entry at a time. */
    if (r->http10) return 505;
    if (!r->depth || !strcmp(r->depth, "infinity")) {
        if (S_ISDIR(c->info.st_mode)) return 403;
    } else if (strcmp(r->depth, "0") && strcmp(r->depth, "1")) {
        return 400;
    }
    if (r->depth && !strcmp(r->depth, "1") && S_ISDIR(c->info.st_mode)) {
        c->dir = snag_directory_open(c->fd);
        if (!c->dir) return path_status(errno);
    }
    return 207;
}

static int
upload_start(const struct spice_dav *d, struct dav_client *c)
{
    const char *name;
    c->parent = path_parent(d, c->path, &name);
    if (c->parent < 0) return path_status(errno);

    snag_file_info existing;
    if (!entry_stat(d, c->parent, name, &existing)) {
        if (c->create_only) return 412;
        if (!S_ISREG(existing.st_mode)) return 409;
    } else if (errno != ENOENT) {
        return path_status(errno);
    }

    char stage[sizeof(c->stage)] = SNAG_DAV_STAGE;
    if (snag_random_id(stage + sizeof(SNAG_DAV_STAGE) - 1u) < 0) return 500;
    /* Keep unpublished bytes in the share root even if the destination
     * directory moves outside the share during the transfer. */
    c->staging = snag_dup_read(d->root);
    if (c->staging < 0) return path_status(errno);
    c->fd = snag_create_private_at(c->staging, stage, true);
    if (c->fd < 0) return path_status(errno);
    memcpy(c->stage, stage, sizeof(c->stage));
    return 0;
}

static int
upload_finish(const struct spice_dav *d, struct dav_client *c)
{
    /* Don't publish into an old directory that was moved during the upload. */
    const char *name;
    int parent = path_parent(d, c->path, &name);
    if (parent < 0) return path_status(errno);
    snag_file_info a, b;
    int ok = snag_fstat(parent, &a) == 0 && snag_fstat(c->parent, &b) == 0 && same_entry(&a, &b);
    close(parent);
    if (!ok) return 409;

    if (snag_fstat(c->fd, &a) < 0 || entry_stat(d, c->staging, c->stage, &b) < 0 ||
        !same_entry(&a, &b)) return 409;
    ok = close(c->fd);
    c->fd = -1;
    if (ok < 0) return path_status(errno);

    snag_file_info existing;
    if (!entry_stat(d, c->parent, name, &existing)) {
        if (c->create_only) return 412;
        if (!S_ISREG(existing.st_mode)) return 409;
        if (snag_rename_at(c->staging, c->stage, c->parent, name) < 0) return path_status(errno);
        *c->stage = '\0';
        return 204;
    }
    if (errno != ENOENT) return path_status(errno);

    /* Install without replacing a name created during the last lookup. */
    if (snag_link_at(c->staging, c->stage, c->parent, name) < 0) {
        return c->create_only && errno == EEXIST ? 412 : path_status(errno);
    }
    return 201;
}

static int
move_to(const struct spice_dav *d, int from, const char *name, const struct dav_request *r)
{
    if (!r->destination) return 400;
    const char *uri = r->destination;
    if (!strncasecmp(uri, "http://", 7)) {
        const char *host = uri + 7;
        uri = strchr(host, '/');
        if (!uri || !r->host || (size_t)(uri - host) != strlen(r->host) ||
            strncasecmp(host, r->host, (size_t)(uri - host))) return 403;
    }
    char path[SNAG_DAV_PATH];
    if (!decode_path(uri, path) || !*path) return 403;
    bool overwrite = !r->overwrite || !strcmp(r->overwrite, "T");
    if (!overwrite && strcmp(r->overwrite, "F")) return 400;

    const char *dest;
    int to = path_parent(d, path, &dest);
    if (to < 0) return path_status(errno);
    snag_file_info st;
    bool present = entry_stat(d, to, dest, &st) == 0;
    int status;
    if (present && !overwrite) {
        status = 412;
    } else if (!present && errno != ENOENT) {
        status = path_status(errno);
    } else if (snag_rename_at(from, name, to, dest) < 0) {
        status = path_status(errno);
    } else {
        status = present ? 204 : 201;
    }
    close(to);
    return status;
}

static int
change_entry(const struct spice_dav *d, struct dav_client *c, const struct dav_request *r)
{
    const char *name;
    int parent = path_parent(d, c->path, &name);
    if (parent < 0) return path_status(errno);

    snag_file_info st;
    int status;
    if (r->method == DAV_MKCOL) {
        status = snag_mkdir_private_at(parent, name) == 0 ? 201 : path_status(errno);
    } else if (entry_stat(d, parent, name, &st) < 0) {
        status = path_status(errno);
    } else if (r->method == DAV_DELETE) {
        /* No recursive delete or symlink traversal. */
        status = snag_unlink_at(parent, name, S_ISDIR(st.st_mode)) == 0 ?
            204 : path_status(errno);
    } else {
        status = move_to(d, parent, name, r);
    }
    close(parent);
    return status;
}

static void
body_done(const struct spice_dav *d, struct dav_client *c)
{
    if (c->method == DAV_PUT) {
        int status = upload_finish(d, c);
        client_files_close(c);
        reply_status(c, status);
    } else {
        struct dav_request r = { .method = DAV_PROPFIND, .depth = c->children ? "1" : "0" };
        reply_status(c, download(d, c, &r));
    }
}

static void
request_ready(struct snag_spice *s, struct dav_client *c)
{
    struct spice_dav *d = s->dav;
    struct dav_request r = {0};
    int status = http_request(c->header, &r);
    c->method = r.method;
    c->http10 = r.http10;
    if (status) goto reply;
    if (d->root < 0) {
        status = 403;
        goto reply;
    }
    if (r.method == DAV_OPTIONS && !strcmp(r.target, "*")) {
        status = 200;
        goto reply;
    }
    if (!decode_path(r.target, c->path)) {
        status = 400;
        goto reply;
    }

    if (r.method >= DAV_PUT) {
        if (!s->writable || !*c->path) {
            status = 403;
            goto reply;
        }
        if (r.conditional || (r.create_only && r.method != DAV_PUT)) {
            status = 412;
            goto reply;
        }
    }
    if (r.method != DAV_PROPFIND && r.method != DAV_PUT && (r.length || r.chunked)) {
        status = r.method == DAV_MKCOL ? 415 : 400;
        goto reply;
    }
    if (r.method == DAV_PUT) {
        if (!r.length_present && !r.chunked) {
            status = 411;
            goto reply;
        }
        c->create_only = r.create_only;
        status = upload_start(d, c);
        if (status) goto reply;
    } else if (r.method == DAV_PROPFIND) {
        /* Clients typically request a subset of the live properties. Return
         * the same read-only property set without parsing guest XML. */
        status = download(d, c, &r);
        if (status != 207) goto reply;
        if (!r.length && !r.chunked) goto reply;
        c->children = c->dir != NULL;
        client_files_close(c);
    } else {
        switch (r.method) {
        case DAV_OPTIONS:
            status = 200;
            break;
        case DAV_GET:
        case DAV_HEAD:
            status = download(d, c, &r);
            break;
        case DAV_MKCOL:
        case DAV_DELETE:
        case DAV_MOVE:
            status = change_entry(d, c, &r);
            break;
        default:
            status = 501;
            break;
        }
        goto reply;
    }

    c->phase = DAV_BODY;
    c->chunked = r.chunked;
    c->expect = r.expect && (r.length || r.chunked);
    c->bytes = r.length;
    if (!r.length && !r.chunked) body_done(d, c);
    return;

reply:
    reply_status(c, status);
}

static bool
append_upload(struct dav_client *c, const unsigned char *data, size_t len)
{
    if (c->fd < 0) return true;
    while (len) {
        ssize_t n = write(c->fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            reply_status(c, n < 0 ? path_status(errno) : 500);
            return false;
        }
        data += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

/* The few chunk syntax bytes span mux frames just like the request header. */
static void
request_body(struct spice_dav *d, struct dav_client *c, const unsigned char *data, size_t len)
{
    while (len && c->phase == DAV_BODY) {
        if (!c->chunked || c->chunk == DAV_CHUNK_BYTES) {
            size_t take = c->bytes < len ? (size_t)c->bytes : len;
            if (!append_upload(c, data, take)) return;
            c->bytes -= take;
            data += take;
            len -= take;
            if (!c->bytes) {
                if (!c->chunked) body_done(d, c);
                else c->chunk = DAV_CHUNK_CRLF;
            }
            continue;
        }

        unsigned char ch = *data++;
        --len;
        if (c->chunk == DAV_CHUNK_SIZE) {
            c->line[c->line_len++] = (char)ch;
            if (ch == '\n') {
                if (c->line_len < 3 || c->line[c->line_len - 2] != '\r') goto malformed;
                c->line[c->line_len - 2] = '\0';
                if (!unsigned_number(c->line, 16, &c->bytes) || c->bytes > INT64_MAX) {
                    goto malformed;
                }
                c->line_len = 0;
                c->chunk = c->bytes ? DAV_CHUNK_BYTES : DAV_CHUNK_END;
            } else if ((ch != '\r' && hex_digit(ch) < 0) || c->line_len == sizeof(c->line)) {
                goto malformed;
            }
        } else {
            if (!c->line_len && ch == '\r') {
                c->line_len = 1;
            } else if (c->line_len == 1 && ch == '\n') {
                c->line_len = 0;
                if (c->chunk == DAV_CHUNK_END) body_done(d, c);
                else c->chunk = DAV_CHUNK_SIZE;
            } else {
                goto malformed;
            }
        }
    }
    return;

malformed:
    reply_status(c, 400);
}

static void
request_bytes(struct snag_spice *s, struct dav_client *c, const unsigned char *data, size_t len)
{
    while (len && c->phase == DAV_REQUEST) {
        if (*data == '\0' || c->header_len == SNAG_DAV_HEADER) {
            reply_status(c, *data == '\0' ? 400 : 431);
            return;
        }
        c->header[c->header_len++] = (char)*data++;
        --len;
        if (c->header_len >= 4u && !memcmp(c->header + c->header_len - 4u, "\r\n\r\n", 4)) {
            c->header[c->header_len] = '\0';
            request_ready(s, c);
        }
    }
    if (c->phase == DAV_BODY && len) request_body(s->dav, c, data, len);
}

static bool
receive_frame(struct snag_spice *s, uint64_t id, const unsigned char *data, size_t len)
{
    struct spice_dav *d = s->dav;
    struct dav_client **empty = NULL;
    for (size_t i = 0; i < SNAG_DAV_CLIENTS; ++i) {
        struct dav_client **slot = &d->clients[i];
        if (!*slot) {
            if (!empty) empty = slot;
        } else if ((*slot)->id == id) {
            if (!len) client_close(slot);
            else if (!d->drop_frame) request_bytes(s, *slot, data, len);
            return true;
        }
    }
    if (!len) return true;
    if (!empty) return false;
    struct dav_client *c = calloc(1, sizeof(*c));
    if (!c) return false;
    *empty = c;
    c->fd = -1;
    c->staging = -1;
    c->parent = -1;
    c->id = id;
    if (d->drop_frame || d->root < 0) reply_status(c, 403);
    else request_bytes(s, c, data, len);
    return true;
}

bool
spice_dav_data(struct snag_spice *s, const unsigned char *data, size_t len)
{
    if (!len) return true;
    struct spice_dav *d = dav_state(s);
    if (!d) return false;
    while (len) {
        size_t target = SNAG_DAV_MUX_HEADER;
        if (d->used >= target) target += spice_get16(d->frame + 8);
        size_t take = target - d->used < len ? target - d->used : len;
        memcpy(d->frame + d->used, data, take);
        d->used += take;
        data += take;
        len -= take;
        if (d->used < SNAG_DAV_MUX_HEADER) continue;
        size_t payload = spice_get16(d->frame + 8);
        if (d->used != SNAG_DAV_MUX_HEADER + payload) continue;
        if (!receive_frame(s, spice_get64(d->frame), d->frame + SNAG_DAV_MUX_HEADER, payload))
            return false;
        d->used = 0;
        d->drop_frame = false;
    }
    return true;
}

static bool
send_frame(struct snag_spice *s, uint64_t id, const void *data, size_t len)
{
    unsigned char frame[SNAG_DAV_MUX_HEADER + SNAG_DAV_BLOCK];
    if (len > SNAG_DAV_BLOCK) return false;
    spice_put64(frame, id);
    spice_put16(frame + 8, (uint16_t)len);
    if (len) memcpy(frame + SNAG_DAV_MUX_HEADER, data, len);
    return spice_dav_send(s, frame, SNAG_DAV_MUX_HEADER + len);
}

static bool
send_chunk(struct snag_spice *s, uint64_t id, const char *body, size_t len)
{
    char chunk[SNAG_DAV_BLOCK];
    int n = snprintf(chunk, sizeof(chunk), "%zx\r\n", len);
    if (n <= 0 || (size_t)n > sizeof(chunk) - 2u || len > sizeof(chunk) - (size_t)n - 2u)
        return false;
    memcpy(chunk + n, body, len);
    memcpy(chunk + n + len, "\r\n", 2u);
    return send_frame(s, id, chunk, (size_t)n + len + 2u);
}

static const char *
http_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 207: return "Multi-Status";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 417: return "Expectation Failed";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 505: return "HTTP Version Not Supported";
    case 507: return "Insufficient Storage";
    default: return "Unknown";
    }
}

static void
http_date(time_t when, char date[32])
{
    static const char *const days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    struct tm tm;
    if (!snag_gmtime(&when, &tm) || tm.tm_year < -1900 || tm.tm_year > 8099) {
        strcpy(date, "Thu, 01 Jan 1970 00:00:00 GMT");
        return;
    }
    snprintf(date, 32, "%s, %02d %s %04d %02d:%02d:%02d GMT",
        days[tm.tm_wday], tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900,
        tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static bool
reply_headers(struct snag_spice *s, struct dav_client *c)
{
    char headers[512];
    char extra[192] = "";
    if ((c->status == 200 && c->method == DAV_OPTIONS) || c->status == 405) {
        snprintf(extra, sizeof(extra), "DAV: 1\r\nAllow: OPTIONS, PROPFIND, GET, HEAD%s\r\n",
            s->writable ? ", PUT, MKCOL, DELETE, MOVE" : "");
    } else if (c->status == 200) {
        char date[32];
        http_date(c->info.st_mtime, date);
        snprintf(extra, sizeof(extra), "Content-Type: application/octet-stream\r\n"
            "Last-Modified: %s\r\n", date);
    }

    char length[96] = "";
    if (c->status == 207) {
        strcpy(length, "Transfer-Encoding: chunked\r\n"
            "Content-Type: application/xml; charset=utf-8\r\n");
        c->phase = DAV_LIST;
    } else {
        if (c->status != 204 && c->status != 304) {
            uint64_t len = c->status == 200 ? c->bytes : 0;
            snprintf(length, sizeof(length), "Content-Length: %" PRIu64 "\r\n", len);
        }
        c->phase = c->status == 200 && c->method == DAV_GET && c->bytes ? DAV_FILE : DAV_EOF;
    }
    int n = snprintf(headers, sizeof(headers),
        "HTTP/1.%c %d %s\r\nConnection: close\r\nCache-Control: no-store\r\n%s%s\r\n",
        c->http10 ? '0' : '1', c->status, http_reason(c->status), length, extra);
    return n > 0 && (size_t)n < sizeof(headers) && send_frame(s, c->id, headers, (size_t)n);
}

static bool
reply_file(struct snag_spice *s, struct dav_client *c)
{
    unsigned char data[SNAG_DAV_BLOCK];
    size_t take = c->bytes < sizeof(data) ? (size_t)c->bytes : sizeof(data);
    ssize_t n = read(c->fd, data, take);
    if (n < 0 && errno == EINTR) return true;
    if (n <= 0) {
        /* A host-side truncate/read error leaves the HTTP body incomplete. */
        c->phase = DAV_EOF;
        return true;
    }
    c->bytes -= (size_t)n;
    if (!c->bytes) c->phase = DAV_EOF;
    return send_frame(s, c->id, data, (size_t)n);
}

static void
entry_href(const char *path, bool directory, char href[SNAG_DAV_PATH * 3u])
{
    static const char hex[] = "0123456789ABCDEF";
    char *p = href;
    *p++ = '/';
    for (const unsigned char *q = (const unsigned char *)path; *q; ++q) {
        if (ascii_alnum(*q) || strchr("/-._~", *q)) {
            *p++ = (char)*q;
        } else {
            *p++ = '%';
            *p++ = hex[*q >> 4];
            *p++ = hex[*q & 15u];
        }
    }
    if (directory && p != href + 1) *p++ = '/';
    *p = '\0';
}

static bool
list_property(struct snag_spice *s, struct dav_client *c, const char *path,
    const snag_file_info *st, bool first)
{
    char href[SNAG_DAV_PATH * 3u], date[32], xml[SNAG_DAV_BLOCK - 32u];
    bool directory = S_ISDIR(st->st_mode);
    entry_href(path, directory, href);
    http_date(st->st_mtime, date);
    int n = snprintf(xml, sizeof(xml), "%s<d:response><d:href>%s</d:href>"
        "<d:propstat><d:prop><d:resourcetype>%s</d:resourcetype>"
        "<d:getlastmodified>%s</d:getlastmodified>"
        "<d:getcontenttype>%s</d:getcontenttype>"
        "<d:getcontentlength>%" PRIuMAX "</d:getcontentlength>"
        "<d:supportedlock/><d:lockdiscovery/>"
        "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>",
        first ? "<?xml version=\"1.0\" encoding=\"utf-8\"?><d:multistatus xmlns:d=\"DAV:\">" : "",
        href, directory ? "<d:collection/>" : "", date,
        directory ? "httpd/unix-directory" : "application/octet-stream",
        directory ? (uintmax_t)0 : (uintmax_t)st->st_size);
    return n > 0 && (size_t)n < sizeof(xml) && send_chunk(s, c->id, xml, (size_t)n);
}

static bool
reply_listing(struct snag_spice *s, struct dav_client *c)
{
    if (!c->bytes) {
        c->bytes = 1u;
        return list_property(s, c, c->path, &c->info, true);
    }
    if (c->dir) {
        errno = 0;
        const char *entry = snag_directory_next(c->dir);
        if (entry) {
            size_t len = strlen(entry);
            if (!public_name(entry, len)) return true;
            for (const unsigned char *p = (const unsigned char *)entry; *p; ++p) {
                if (*p < 32 || *p == 127 || *p == '\\') return true;
            }
            char path[SNAG_DAV_PATH];
            int n = snprintf(path, sizeof(path), "%s%s%s", c->path, *c->path ? "/" : "",
                entry);
            if (n <= 0 || (size_t)n >= sizeof(path)) return true;
            snag_file_info st;
            if (entry_stat(s->dav, c->fd, entry, &st) < 0) return true;
            return list_property(s, c, path, &st, false);
        }
        if (errno) {
            c->phase = DAV_EOF;
            return true;
        }
    }

    static const char finish[] = "10\r\n</d:multistatus>\r\n0\r\n\r\n";
    c->phase = DAV_EOF;
    return send_frame(s, c->id, finish, sizeof(finish) - 1u);
}

bool
spice_dav_poll(struct snag_spice *s)
{
    struct spice_dav *d = s->dav;
    if (!d) return true;
    for (size_t i = 0; i < SNAG_DAV_CLIENTS; ++i) {
        struct dav_client **slot = &d->clients[d->next];
        d->next = (d->next + 1u) % SNAG_DAV_CLIENTS;
        struct dav_client *c = *slot;
        if (!c) continue;
        switch (c->phase) {
        case DAV_REQUEST:
            break;
        case DAV_BODY:
            if (c->expect) {
                static const char interim[] = "HTTP/1.1 100 Continue\r\n\r\n";
                c->expect = false;
                return send_frame(s, c->id, interim, sizeof(interim) - 1u);
            }
            break;
        case DAV_REPLY:
            return reply_headers(s, c);
        case DAV_FILE:
            return reply_file(s, c);
        case DAV_LIST:
            return reply_listing(s, c);
        case DAV_EOF:
            if (!send_frame(s, c->id, NULL, 0)) return false;
            client_close(slot);
            return true;
        }
    }
    return true;
}

#else

bool
spice_dav_available(void)
{
    return false;
}

bool
snag_spice_folder(struct snag_spice *s, const char *path, bool writable)
{
    (void)writable;
    s->writable = false;
    return path == NULL;
}

void
spice_dav_free(struct snag_spice *s)
{
    s->writable = false;
}

bool
spice_dav_data(struct snag_spice *s, const unsigned char *data, size_t len)
{
    (void)s;
    (void)data;
    return len == 0;
}

bool
spice_dav_poll(struct snag_spice *s)
{
    (void)s;
    return true;
}

#endif /* Native descriptor-relative filesystem APIs */
