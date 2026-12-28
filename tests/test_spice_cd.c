/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    SECTOR = 2048,
    BLOCKS = 72,
    FIRST_LBA = 4,
    READ_BLOCKS = 35,
    READ_BYTES = READ_BLOCKS * SECTOR,
    HEADER = 16,
    BULK = 10,
};

static unsigned char image[BLOCKS * SECTOR];
static unsigned char pending[HEADER + BULK + READ_BYTES];
static size_t pending_len;
static unsigned char last[HEADER + BULK + READ_BYTES];
static uint64_t next_id = UINT64_C(0x1020304050607080);
static const uint32_t tag = UINT32_C(0xabcdef98);

bool
spice_usb_send(struct snag_spice *s, const void *buf, size_t count)
{
    (void)s;
    assert(count <= sizeof(pending) - pending_len);
    memcpy(pending + pending_len, buf, count);
    pending_len += count;
    return true;
}

static const unsigned char *
receive(size_t hdr, uint32_t type, uint64_t id, size_t len)
{
    size_t last_len = hdr + len;
    assert(pending_len >= last_len);
    assert(spice_get32(pending) == type);
    assert(spice_get32(pending + 4) == len);
    assert((hdr == HEADER ? spice_get64(pending + 8) : spice_get32(pending + 8)) == id);
    memcpy(last, pending, last_len);
    pending_len -= last_len;
    memmove(pending, pending + last_len, pending_len);
    return last + hdr;
}

static void
packet(struct snag_spice *s, uint32_t type, uint64_t id, const void *buf, size_t len)
{
    unsigned char hdr[HEADER];
    spice_put32(hdr, type);
    spice_put32(hdr + 4, (uint32_t)len);
    spice_put64(hdr + 8, id);
    /* Both the length and the high bits of the ID cross a transport boundary. */
    assert(spice_usb_data(s, hdr, 5));
    assert(spice_usb_data(s, hdr + 5, sizeof(hdr) - 5));
    if (len) {
        const unsigned char *p = buf;
        assert(spice_usb_data(s, p, 1));
        assert(spice_usb_data(s, p + 1, len - 1));
    }
}

static const unsigned char *
control(struct snag_spice *s, unsigned char kind, unsigned char request,
    uint16_t value, uint16_t len, unsigned char status, uint16_t actual)
{
    unsigned char data[10] = {kind & 0x80, request, kind};
    spice_put16(data + 4, value);
    spice_put16(data + 8, len);
    uint64_t id = next_id++;
    packet(s, 100, id, data, sizeof(data));
    const unsigned char *p = receive(HEADER, 100, id, sizeof(data) + actual);
    assert(p[0] == data[0] && p[1] == request && p[2] == kind && p[3] == status);
    assert(spice_get16(p + 4) == value && spice_get16(p + 8) == actual);
    assert(!pending_len);
    return p + sizeof(data);
}

static const unsigned char *
bulk(struct snag_spice *s, unsigned char ep, const void *data, uint32_t len,
    unsigned char status, uint32_t actual)
{
    unsigned char req[BULK + SECTOR] = {ep};
    uint64_t id = next_id++;
    spice_put16(req + 2, (uint16_t)len);
    spice_put16(req + 8, (uint16_t)(len >> 16));
    if (data) {
        assert(len <= SECTOR && ep == 1);
        memcpy(req + BULK, data, len);
    }
    packet(s, 101, id, req, BULK + (data ? len : 0));
    const unsigned char *p = receive(HEADER, 101, id, BULK + (ep == 0x81 ? actual : 0));
    assert(p[0] == ep && p[1] == status && !spice_get32(p + 4));
    assert((spice_get16(p + 2) | (uint32_t)spice_get16(p + 8) << 16) == actual);
    assert(!pending_len);
    return p + BULK;
}

static void
command(struct snag_spice *s, bool input, uint32_t len, const unsigned char *cdb, size_t size)
{
    unsigned char cbw[31] = {'U', 'S', 'B', 'C'};
    assert(size <= 16);
    spice_put32(cbw + 4, tag);
    spice_put32(cbw + 8, len);
    cbw[12] = input ? 0x80 : 0;
    cbw[14] = (unsigned char)size;
    memcpy(cbw + 15, cdb, size);
    (void)bulk(s, 1, cbw, sizeof(cbw), 0, sizeof(cbw));
}

static void
csw(struct snag_spice *s, unsigned char status, uint32_t residue)
{
    const unsigned char *p = bulk(s, 0x81, NULL, 13, 0, 13);
    assert(!memcmp(p, "USBS", 4));
    assert(spice_get32(p + 4) == tag && spice_get32(p + 8) == residue);
    assert(p[12] == status);
}

static void
sense(struct snag_spice *s, unsigned char key, unsigned char asc)
{
    const unsigned char request[6] = {3, 0, 0, 0, 18};
    command(s, true, 18, request, sizeof(request));
    const unsigned char *p = bulk(s, 0x81, NULL, 18, 0, 18);
    assert(p[0] == 0x70 && p[2] == key && p[12] == asc);
    csw(s, 0, 0);
}

static void
check_lifecycle(struct snag_spice *s, const char *path)
{
    assert(!snag_spice_cd(s, path));
    assert(spice_usb_start(s));
    const unsigned char *version = receive(12, 0, 0, 68);
    assert(!memcmp(version, "snajpagent USB CD-ROM", 21));
    assert(spice_get32(version + 64) == 0x72);
    assert(!snag_spice_cd(s, "/"));
    assert(!snag_spice_cd(s, "relative.iso"));
    assert(s->slots == 1);
    assert(snag_spice_cd(s, path));
    assert(!s->slots && !pending_len);
    assert(!snag_spice_cd(s, path));

    /* HELLO and the first RESET can share one chunk even though they have
     * different header sizes once 64-bit IDs are negotiated. */
    unsigned char stream[80 + HEADER] = {0};
    spice_put32(stream + 4, 68);
    spice_put32(stream + 76, UINT32_MAX);
    spice_put32(stream + 80, 3);
    assert(spice_usb_data(s, stream, 71));
    assert(spice_usb_data(s, stream + 71, sizeof(stream) - 71));
    const unsigned char *p = receive(HEADER, 5, 0, 160);
    assert(p[1] == 2 && p[17] == 2 && p[2] == 255);
    p = receive(HEADER, 4, 0, 132);
    assert(spice_get32(p) == 1 && p[36] == 8 && p[68] == 6 && p[100] == 0x50);
    p = receive(HEADER, 1, 0, 10);
    assert(p[0] == 1);
    assert(!pending_len);

    p = control(s, 0x80, 6, 0x0100, 64, 0, 18);
    assert(p[0] == 18 && p[1] == 1 && p[7] == 64 && p[17] == 1);
    p = control(s, 0x80, 6, 0x0200, 64, 0, 32);
    assert(p[1] == 2 && spice_get16(p + 2) == 32 && p[20] == 0x81 && p[27] == 1);
    unsigned char config = 1;
    uint64_t id = next_id++;
    packet(s, 6, id, &config, sizeof(config));
    p = receive(HEADER, 8, id, 2);
    assert(p[0] == 0 && p[1] == 1);
    p = control(s, 0xa1, 0xfe, 0, 1, 0, 1);
    assert(p[0] == 0);
}

static void
check_reads(struct snag_spice *s)
{
    const unsigned char capacity[10] = {0x25};
    command(s, true, 8, capacity, sizeof(capacity));
    const unsigned char cap[8] = {0, 0, 0, BLOCKS - 1, 0, 0, 8, 0};
    assert(!memcmp(bulk(s, 0x81, NULL, 8, 0, 8), cap, sizeof(cap)));
    csw(s, 0, 0);

    /* A reply above 64 KiB exercises negotiated 32-bit bulk length in
     * both directions of the envelope (the disk need not fit in memory). */
    const unsigned char read10[10] = {0x28, 0, 0, 0, 0, FIRST_LBA, 0, 0, READ_BLOCKS};
    command(s, true, READ_BYTES, read10, sizeof(read10));
    const unsigned char *p = bulk(s, 0x81, NULL, READ_BYTES, 0, READ_BYTES);
    assert(!memcmp(p, image + FIRST_LBA * SECTOR, READ_BYTES));
    csw(s, 0, 0);

    /* Split data around a non-sector boundary; pread must retain the cursor. */
    const unsigned char read12[12] = {0xa8, 0, 0, 0, 0, FIRST_LBA, 0, 0, 0, 1};
    command(s, true, SECTOR, read12, sizeof(read12));
    p = bulk(s, 0x81, NULL, 1025, 0, 1025);
    assert(!memcmp(p, image + FIRST_LBA * SECTOR, 1025));
    p = bulk(s, 0x81, NULL, SECTOR - 1025, 0, SECTOR - 1025);
    assert(!memcmp(p, image + FIRST_LBA * SECTOR + 1025, SECTOR - 1025));
    csw(s, 0, 0);

    const unsigned char beyond[10] = {0x28, 0, 0, 0, 0, BLOCKS - 1, 0, 0, 2};
    command(s, true, 2 * SECTOR, beyond, sizeof(beyond));
    (void)bulk(s, 0x81, NULL, 2 * SECTOR, 0, 0);
    csw(s, 1, 2 * SECTOR);
    sense(s, 5, 0x21);
}

static void
check_read_only(struct snag_spice *s, int original)
{
    unsigned char bytes[SECTOR];
    memset(bytes, 0x5a, sizeof(bytes));
    const unsigned char write10[10] = {0x2a, 0, 0, 0, 0, FIRST_LBA, 0, 0, 1};
    command(s, false, SECTOR, write10, sizeof(write10));
    (void)bulk(s, 1, bytes, 1024, 0, 1024);
    (void)bulk(s, 1, bytes + 1024, 1024, 0, 1024);
    csw(s, 1, SECTOR);
    sense(s, 7, 0x27);
    sense(s, 0, 0);
    assert(pread(original, bytes, sizeof(bytes), FIRST_LBA * SECTOR) == sizeof(bytes));
    assert(!memcmp(bytes, image + FIRST_LBA * SECTOR, sizeof(bytes)));

    const unsigned char invalid[31] = {0};
    (void)bulk(s, 1, invalid, sizeof(invalid), 4, 0);
    (void)bulk(s, 0x81, NULL, 13, 4, 0);
    (void)control(s, 0x21, 0xff, 0, 0, 0, 0);
    const unsigned char ready[6] = {0};
    command(s, false, 0, ready, sizeof(ready));
    csw(s, 0, 0);
}

int
main(void)
{
    char temporary[] = "/tmp/snag-cd.XXXXXX";
    int fd = mkstemp(temporary);
    assert(fd >= 0);
    char *path = realpath(temporary, NULL);
    assert(path);
    for (size_t i = 0; i < sizeof(image); i++) image[i] = (unsigned char)(i ^ (i >> 10));
    memcpy(image + 16 * SECTOR + 1, "CD001", 5);
    assert(write(fd, image, sizeof(image)) == sizeof(image));

    struct snag_spice s = {.slots = 1};
    check_lifecycle(&s, path);
    /* The path no longer resolves, but the inserted medium is already open. */
    assert(unlink(path) == 0);
    check_reads(&s);
    check_read_only(&s, fd);
    assert(snag_spice_cd(&s, NULL) && s.slots == 1);
    (void)receive(HEADER, 2, 0, 0);
    assert(!pending_len && !snag_spice_cd(&s, path));

    /* Reject a truncated bulk envelope rather than treating missing bytes
     * as either a command or a data payload. */
    unsigned char malformed[HEADER] = {0};
    spice_put32(malformed, 101);
    spice_put32(malformed + 4, BULK - 1);
    assert(!spice_usb_data(&s, malformed, sizeof(malformed)));
    spice_usb_free(&s);
    assert(!s.usb);
    close(fd);
    free(path);
    puts("SPICE USB CD regression tests passed");
    return 0;
}
