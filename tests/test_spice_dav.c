/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"

#include <assert.h>
#include <stdio.h>

#include "fs.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SNAG_TEST_MUX 10u
#define SNAG_TEST_BLOCK 16384u

struct response {
    uint64_t id;
    unsigned char data[65536];
    size_t len;
    bool closed;
};

static struct snag_spice client;
static struct response replies[2];
static unsigned int sent;

bool
spice_dav_send(struct snag_spice *s, const void *data, size_t len)
{
    const unsigned char *p = data;
    assert(s == &client);
    assert(++sent == 1u);
    assert(len >= SNAG_TEST_MUX && len <= SNAG_TEST_MUX + SNAG_TEST_BLOCK);
    size_t payload = spice_get16(p + 8);
    assert(len == SNAG_TEST_MUX + payload);
    for (size_t i = 0; i < sizeof(replies) / sizeof(*replies); ++i) {
        struct response *r = &replies[i];
        if (r->id != spice_get64(p)) continue;
        assert(!r->closed);
        assert(r->len + payload < sizeof(r->data));
        memcpy(r->data + r->len, p + SNAG_TEST_MUX, payload);
        r->len += payload;
        r->data[r->len] = '\0';
        if (!payload) r->closed = true;
        return true;
    }
    assert(!"unexpected mux client");
    return false;
}

static void
poll_once(void)
{
    sent = 0;
    assert(spice_dav_poll(&client));
}

static void
drain(struct response *r)
{
    for (unsigned int i = 0; i < 128u && !r->closed; ++i) poll_once();
    assert(r->closed);
}

static size_t
mux(unsigned char *buf, uint64_t id, const void *data, size_t len)
{
    assert(len <= UINT16_MAX);
    spice_put64(buf, id);
    spice_put16(buf + 8, (uint16_t)len);
    if (len) memcpy(buf + SNAG_TEST_MUX, data, len);
    return SNAG_TEST_MUX + len;
}

static void
feed(const void *p, size_t len)
{
    sent = 0;
    assert(spice_dav_data(&client, p, len));
    assert(sent == 0);
}

static void
frame(uint64_t id, const void *p, size_t len)
{
    unsigned char data[SNAG_TEST_MUX + SNAG_TEST_BLOCK];
    assert(len <= SNAG_TEST_BLOCK);
    size_t n = mux(data, id, p, len);
    /* Split all fixed-width wire fields and the following payload. */
    feed(data, 7);
    feed(data + 7, 2);
    feed(data + 9, n - 9u);
}

static void
text(uint64_t id, const char *request)
{
    frame(id, request, strlen(request));
}

static void
response_start(size_t slot, uint64_t id)
{
    memset(&replies[slot], 0, sizeof(replies[slot]));
    replies[slot].id = id;
}

static const char *
status(struct response *r, int expected)
{
    char prefix[24];
    snprintf(prefix, sizeof(prefix), "HTTP/1.1 %d ", expected);
    if (strncmp((const char *)r->data, prefix, strlen(prefix))) {
        fprintf(stderr, "expected %s, received %.240s\n", prefix, r->data);
        assert(!"DAV reply status");
    }
    const char *body = strstr((const char *)r->data, "\r\n\r\n");
    assert(body);
    return body + 4;
}

static void
request(const char *req, int code)
{
    const uint64_t id = (uint64_t)0xfedcba9876543210ULL;
    response_start(0, id);
    text(id, req);
    drain(&replies[0]);
    status(&replies[0], code);
}

static void
put_fixture(const char *name, const void *data, size_t len)
{
    FILE *f = fopen(name, "wb");
    assert(f);
    assert(fwrite(data, 1, len, f) == len);
    assert(fclose(f) == 0);
}

static void
expect_file(const char *name, const char *value)
{
    char actual[128];
    FILE *f = fopen(name, "rb");
    assert(f);
    size_t len = fread(actual, 1, sizeof(actual), f);
    assert(!ferror(f));
    assert(fclose(f) == 0);
    assert(len == strlen(value) && !memcmp(actual, value, len));
}

static void
expect_missing(const char *name)
{
    snag_file_info st;
    assert(snag_lstat(name, &st) == -1 && errno == ENOENT);
}

static void
readonly_cases(const char *share)
{
    assert(!client.port); /* Offering before the guest daemon opens the port is allowed. */
    assert(snag_spice_folder(&client, share, false));
    assert(!snag_spice_folder(&client, share, true));
    assert(!client.writable);
    request("OPTIONS / HTTP/1.1\r\nHost: fixture\r\n\r\n", 200);
    assert(strstr((const char *)replies[0].data, "DAV: 1\r\n"));
    assert(!strstr((const char *)replies[0].data, "PUT"));
    request("GET /plain HTTP/1.1\r\n\r\n", 200);
    assert(!strcmp(status(&replies[0], 200), "before"));
    request("HEAD /plain HTTP/1.1\r\n\r\n", 200);
    assert(strstr((const char *)replies[0].data, "Content-Length: 6\r\n"));
    assert(!*status(&replies[0], 200));
    request("PUT /plain HTTP/1.1\r\nContent-Length: 3\r\n\r\nnew", 403);
    request("MKCOL /new-dir HTTP/1.1\r\n\r\n", 403);
    request("MOVE /plain HTTP/1.1\r\nDestination: /moved\r\n\r\n", 403);
    request("DELETE /plain HTTP/1.1\r\n\r\n", 403);
    expect_file("share/plain", "before");

    /* The HTTP header and the envelope can be split independently. Two IDs
     * also share one VMC message without merging their responses. */
    unsigned char buf[256];
    static const char prop1[] = "PROPFIND / HTTP/1.1\r\nDept";
    static const char prop2[] = "h: 1\r\nContent-Length: 5\r\n\r\n<d/> ";
    static const char head[] = "HEAD /plain HTTP/1.1\r\n\r\n";
    response_start(0, 7);
    response_start(1, 8);
    text(7, prop1);
    size_t n = mux(buf, 8, head, sizeof(head) - 1u);
    n += mux(buf + n, 7, prop2, sizeof(prop2) - 1u);
    feed(buf, n);
    drain(&replies[0]);
    drain(&replies[1]);
    assert(!*status(&replies[1], 200));

    const char *p = status(&replies[0], 207);
    char xml[8192];
    size_t used = 0;
    while (true) {
        char *end;
        size_t chunk = strtoul(p, &end, 16);
        assert(end != p && !strncmp(end, "\r\n", 2));
        p = end + 2;
        if (!chunk) break;
        assert(chunk < sizeof(xml) - used && chunk + 2u <= strlen(p));
        memcpy(xml + used, p, chunk);
        used += chunk;
        p += chunk;
        assert(!strncmp(p, "\r\n", 2));
        p += 2;
    }
    xml[used] = '\0';
    assert(!strcmp(p, "\r\n"));
    assert(strstr(xml, "<d:href>/</d:href>"));
    assert(strstr(xml, "<d:href>/plain</d:href>"));
    assert(strstr(xml, "<d:href>/a%20%26%25</d:href>"));
    assert(!strstr(xml, "outside") && !strstr(xml, "hardlink") && !strstr(xml, "fifo"));
    assert(strstr(xml, "</d:multistatus>"));

    request("GET /large HTTP/1.1\r\n\r\n", 200);
    const char *large = status(&replies[0], 200);
    assert(replies[0].len - (size_t)(large - (const char *)replies[0].data) == 40000u);
    for (size_t i = 0; i < 40000u; ++i) assert((unsigned char)large[i] == (unsigned char)i);

    request("GET /a%20%26%25 HTTP/1.1\r\n\r\n", 200);
#ifdef _WIN32
    request("GET /plain%3Astream HTTP/1.1\r\n\r\n", 400);
    request("GET /plain. HTTP/1.1\r\n\r\n", 400);
#else
    request("GET /outside-file HTTP/1.1\r\n\r\n", 403);
    request("GET /outside-dir/secret HTTP/1.1\r\n\r\n", 404);
    request("GET /fifo HTTP/1.1\r\n\r\n", 403);
#endif
    request("GET /hardlink HTTP/1.1\r\n\r\n", 403);
    request("GET /%2e%2E/outside/secret HTTP/1.1\r\n\r\n", 400);
    request("GET /x%2Fy HTTP/1.1\r\n\r\n", 400);
    request("GET /x%5cy HTTP/1.1\r\n\r\n", 400);
    request("GET /a%00x HTTP/1.1\r\n\r\n", 400);
    request("PROPFIND / HTTP/1.1\r\nDepth: infinity\r\n\r\n", 403);
    assert(snag_spice_folder(&client, NULL, false));
}

static void
writable_cases(const char *share)
{
    assert(snag_spice_folder(&client, share, true));
    assert(client.writable);
    request("OPTIONS * HTTP/1.1\r\nHost: fixture\r\n\r\n", 200);
    assert(strstr((const char *)replies[0].data, "PUT, MKCOL, DELETE, MOVE"));
#ifdef _WIN32
    request("PUT /C%3A/file HTTP/1.1\r\nContent-Length: 1\r\n\r\nx", 400);
#else
    request("PUT /outside-file HTTP/1.1\r\nContent-Length: 1\r\n\r\nx", 403);
    request("PUT /outside-dir/secret HTTP/1.1\r\nContent-Length: 1\r\n\r\nx", 404);
    request("DELETE /outside-file HTTP/1.1\r\n\r\n", 403);
#endif
    request("PUT /hardlink HTTP/1.1\r\nContent-Length: 1\r\n\r\nx", 403);
    request("DELETE / HTTP/1.1\r\n\r\n", 403);
    request("MOVE /plain HTTP/1.1\r\nDestination: /%2E%2E/outside/secret\r\n\r\n", 403);
    request("MOVE /plain HTTP/1.1\r\nHost: fixture\r\n"
        "Destination: http://unexpected/secret\r\n\r\n", 403);
    expect_file("outside/secret", "private");
    request("PUT /plain HTTP/1.1\r\nIf-None-Match: *\r\nContent-Length: 1\r\n\r\nx", 412);
    request("PUT /plain HTTP/1.1\r\nIf-Match: \"wrong\"\r\nContent-Length: 1\r\n\r\nx", 412);
    request("PUT /plain HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", 400);
    request("PUT /plain HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\nx", 400);
    request("PUT /plain HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\nx", 400);
    expect_file("share/plain", "before");

    response_start(0, 9);
    text(9, "PUT /plain HTTP/1.1\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n");
    poll_once();
    assert(!strcmp((const char *)replies[0].data, "HTTP/1.1 100 Continue\r\n\r\n"));
    response_start(0, 9);
    text(9, "af");
    expect_file("share/plain", "before");
    text(9, "ter");
    drain(&replies[0]);
    status(&replies[0], 204);
    expect_file("share/plain", "after");

    request("MKCOL /created HTTP/1.1\r\n\r\n", 201);
    response_start(0, 10);
    text(10, "PUT /created/partial HTTP/1.1\r\nContent-Length: 9\r\n\r\nshort");
    frame(10, NULL, 0);
    expect_missing("share/created/partial");
    request("DELETE /created HTTP/1.1\r\n\r\n", 204); /* No leftover staging file. */

    request("PUT /chunked HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "2\r\nch\r\n5\r\nunked\r\n0\r\n\r\n", 201);
    expect_file("share/chunked", "chunked");
    request("MOVE /chunked HTTP/1.1\r\nDestination: /plain\r\nOverwrite: F\r\n\r\n", 412);
    request("MOVE /chunked HTTP/1.1\r\nHost: fixture\r\n"
        "Destination: http://fixture/moved\r\nOverwrite: F\r\n\r\n", 201);
    expect_missing("share/chunked");
    expect_file("share/moved", "chunked");
    request("DELETE /moved HTTP/1.1\r\n\r\n", 204);
    expect_missing("share/moved");

    assert(snag_spice_folder(&client, NULL, false));
}

static void
lifecycle_cases(const char *share)
{
    request("GET /plain HTTP/1.1\r\n\r\n", 403);
    assert(snag_spice_folder(&client, share, true));
    response_start(0, 11);
    text(11, "GET /large HTTP/1.1\r\n\r\n");
    poll_once(); /* Only the status/headers are queued. */
    assert(!*status(&replies[0], 200));
    response_start(1, 12);
    text(12, "PUT /plain HTTP/1.1\r\nContent-Length: 6\r\n\r\nnew");
    unsigned char tail[16];
    size_t n = mux(tail, 12, "new", 3);
    feed(tail, 11);
    assert(snag_spice_folder(&client, NULL, false));
    assert(!client.writable);
    assert(snag_spice_folder(&client, share, true));
    feed(tail + 11, n - 11);
    drain(&replies[0]);
    drain(&replies[1]);
    assert(!*status(&replies[0], 200));
    status(&replies[1], 403);
    expect_file("share/plain", "after");

    request("MKCOL /old HTTP/1.1\r\n\r\n", 201);
    response_start(0, 13);
    text(13, "PUT /old/item HTTP/1.1\r\nContent-Length: 6\r\n\r\npin");
    assert(rename("share/old", "outside/moved") == 0);
    request("MKCOL /old HTTP/1.1\r\n\r\n", 201);
    response_start(0, 13);
    text(13, "ned");
    drain(&replies[0]);
    status(&replies[0], 409);
    expect_missing("outside/moved/item");
    assert(rmdir("outside/moved") == 0);
    assert(rmdir("share/old") == 0);

    spice_dav_free(&client);
    spice_dav_free(&client);
    assert(!client.dav && !client.writable);
}

int
#ifdef _WIN32
wmain(void)
#else
main(void)
#endif
{
    if (!spice_dav_available()) return 0;
    char *start = snag_realpath(".");
    char temp[SNAG_ID_HEX_LEN + 1];
    assert(start && !snag_random_id(temp));
    assert(!snag_mkdir_private(temp) && chdir(temp) == 0);
    char *cwd = snag_realpath(".");
    assert(cwd);
    assert(!snag_mkdir_private("share") && !snag_mkdir_private("outside"));
    put_fixture("outside/secret", "private", 7);
    put_fixture("share/plain", "before", 6);
    put_fixture("share/a &%", "encoded", 7);
    unsigned char large[40000];
    for (size_t i = 0; i < sizeof(large); ++i) large[i] = (unsigned char)i;
    put_fixture("share/large", large, sizeof(large));
#ifdef _WIN32
    assert(CreateHardLinkA("share/hardlink", "outside/secret", NULL));
#else
    assert(mkfifo("share/fifo", 0600) == 0);
    assert(link("outside/secret", "share/hardlink") == 0);
    assert(symlink("../outside/secret", "share/outside-file") == 0);
    assert(symlink("../outside", "share/outside-dir") == 0);
    assert(symlink("share", "offer-symlink") == 0);

#endif
    char share[4096], symlink_path[4096];
    assert(snprintf(share, sizeof(share), "%s/share", cwd) < (int)sizeof(share));
    assert(snprintf(symlink_path, sizeof(symlink_path), "%s/offer-symlink", cwd) <
        (int)sizeof(symlink_path));
    free(cwd);
    assert(!snag_spice_folder(&client, share, false));
    client.webdav = true;
    assert(!snag_spice_folder(&client, symlink_path, false));
    readonly_cases(share);
    writable_cases(share);
    lifecycle_cases(share);

#ifndef _WIN32
    assert(unlink("offer-symlink") == 0);
    assert(unlink("share/outside-dir") == 0);
    assert(unlink("share/outside-file") == 0);
    assert(unlink("share/fifo") == 0);
#endif
    assert(unlink("share/hardlink") == 0);
    assert(unlink("share/large") == 0);
    assert(unlink("share/a &%") == 0);
    assert(unlink("share/plain") == 0);
    assert(unlink("outside/secret") == 0);
    assert(rmdir("share") == 0 && rmdir("outside") == 0);
    assert(chdir(start) == 0 && rmdir(temp) == 0);
    free(start);
    puts("SPICE DAV mux, filesystem and revocation tests passed");
    return 0;
}
