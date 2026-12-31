/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"
#include "fs.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* usbredir's stream envelope and the subset for a USB mass storage device. */
enum usb_redir_type {
    UR_HELLO = 0,
    UR_CONNECT = 1,
    UR_DISCONNECT = 2,
    UR_RESET = 3,
    UR_INTERFACES = 4,
    UR_ENDPOINTS = 5,
    UR_SET_CONFIG = 6,
    UR_GET_CONFIG = 7,
    UR_CONFIG_STATUS = 8,
    UR_SET_ALT = 9,
    UR_GET_ALT = 10,
    UR_ALT_STATUS = 11,
    UR_CANCEL = 21,
    UR_CONTROL = 100,
    UR_BULK = 101,
};

enum {
    UR_CAP_VERSION = 1u << 1,
    UR_CAP_EP_SIZE = 1u << 4,
    UR_CAP_ID64 = 1u << 5,
    UR_CAP_BULK32 = 1u << 6,
    UR_CAPS = UR_CAP_VERSION | UR_CAP_EP_SIZE | UR_CAP_ID64 | UR_CAP_BULK32,
    UR_STALL = 4,
    UR_VERSION_SIZE = 64,
    UR_CTRL_SIZE = 10,
};

/* libusbredir accepts at most this much data in one frame. */
#define SNAG_UR_DATA_MAX (128u * 1024u * 1024u)

enum {
    CD_SECTOR = 2048,
    CD_CBW_SIZE = 31,
    CD_CSW_SIZE = 13,
    CD_EP_OUT = 0x01,
    CD_EP_IN = 0x81,
    CD_EP_SIZE = 64,
    CD_CLASS = 0x08,
    CD_SUBCLASS = 0x06,
    CD_PROTOCOL = 0x50,
    CD_VID = 0xf055,
    CD_PID = 0x4344,
    CD_VERSION = 0x0100,
};

enum cd_phase {
    CD_COMMAND,
    CD_DATA_IN,
    CD_DISCARD_OUT,
    CD_STATUS,
    CD_RESET_REQUIRED,
};

struct spice_usb {
    /* Keep only the header, capability word, or command wrapper. OUT data
     * other than a CBW is drained without allocation or access to the file. */
    unsigned char frame[16 + UR_VERSION_SIZE + 4];
    size_t received, frame_size;
    bool greeted;
    uint32_t caps;
    unsigned char config;
    int fd;
    uint32_t blocks;

    enum cd_phase phase;
    uint32_t tag, residue, discard;
    unsigned char sense_key, sense_asc, sense_ascq, command_status;
    unsigned char reply[64];
    uint32_t reply_len, reply_pos;
    uint64_t disk_len, disk_pos;
};

static size_t
usb_header_size(const struct spice_usb *usb)
{
    return usb->caps & UR_CAP_ID64 ? 16 : 12;
}

static size_t
usb_header(struct spice_usb *usb, unsigned char *p, uint32_t type, uint64_t id, size_t len)
{
    size_t size = usb_header_size(usb);
    spice_put32(p, type);
    spice_put32(p + 4, (uint32_t)len);
    if (size == 16) spice_put64(p + 8, id);
    else spice_put32(p + 8, (uint32_t)id);
    return size;
}

static bool
usb_send(struct snag_spice *s, uint32_t type, uint64_t id, const void *payload, size_t len)
{
    unsigned char message[16 + 160];
    if (len > sizeof(message) - 16) return false;
    size_t header = usb_header(s->usb, message, type, id, len);
    if (len) memcpy(message + header, payload, len);
    return spice_usb_send(s, message, header + len);
}

static bool
usb_interfaces(struct snag_spice *s)
{
    unsigned char endpoints[160] = {0};
    unsigned char interfaces[132] = {0};
    memset(endpoints, 255, 32);
    endpoints[0] = 0;
    endpoints[16] = 0;
    spice_put16(endpoints + 96, 64);
    spice_put16(endpoints + 96 + 16 * 2, 64);
    /* Announce the default configuration's endpoints on first attach, too. */
    endpoints[CD_EP_OUT] = 2;
    endpoints[16 + (CD_EP_IN & 15)] = 2;
    spice_put16(endpoints + 96 + CD_EP_OUT * 2, CD_EP_SIZE);
    spice_put16(endpoints + 96 + (16 + (CD_EP_IN & 15)) * 2, CD_EP_SIZE);
    spice_put32(interfaces, 1);
    interfaces[36] = CD_CLASS;
    interfaces[68] = CD_SUBCLASS;
    interfaces[100] = CD_PROTOCOL;
    size_t len = s->usb->caps & UR_CAP_EP_SIZE ? sizeof(endpoints) : 96;
    return usb_send(s, UR_ENDPOINTS, 0, endpoints, len) &&
        usb_send(s, UR_INTERFACES, 0, interfaces, sizeof(interfaces));
}

static bool
usb_attach(struct snag_spice *s)
{
    unsigned char device[10] = {1}; /* Full speed; class is on the interface. */
    spice_put16(device + 4, CD_VID);
    spice_put16(device + 6, CD_PID);
    spice_put16(device + 8, CD_VERSION);
    size_t len = s->usb->caps & UR_CAP_VERSION ? sizeof(device) : 8;
    return usb_interfaces(s) && usb_send(s, UR_CONNECT, 0, device, len);
}

static void
cd_reset(struct spice_usb *usb)
{
    usb->phase = CD_COMMAND;
    usb->sense_key = 0;
    usb->sense_asc = 0;
    usb->sense_ascq = 0;
}

static bool
usb_control(struct snag_spice *s, uint64_t id, const unsigned char *p, size_t len)
{
    static const unsigned char device[] = {
        18, 1, 0, 2, 0, 0, 0, 64,
        CD_VID & 255, CD_VID >> 8, CD_PID & 255, CD_PID >> 8,
        CD_VERSION & 255, CD_VERSION >> 8, 0, 0, 0, 1,
    };
    static const unsigned char configuration[] = {
        9, 2, 32, 0, 1, 1, 0, 0x80, 50,
        9, 4, 0, 0, 2, CD_CLASS, CD_SUBCLASS, CD_PROTOCOL, 0,
        7, 5, CD_EP_IN, 2, CD_EP_SIZE, 0, 0,
        7, 5, CD_EP_OUT, 2, CD_EP_SIZE, 0, 0,
    };
    static const unsigned char language[] = {4, 3, 0x09, 0x04};
    struct spice_usb *usb = s->usb;
    unsigned char out[UR_CTRL_SIZE + sizeof(configuration)] = {0};
    size_t want = spice_get16(p + 8);
    bool input = (p[2] & 0x80) != 0;
    if (p[0] != (input ? 0x80 : 0) || len != UR_CTRL_SIZE + (input ? 0 : want))
        return false;

    memcpy(out, p, UR_CTRL_SIZE);
    unsigned char *data = out + UR_CTRL_SIZE;
    uint16_t value = spice_get16(p + 4), index = spice_get16(p + 6);
    uint16_t request = (uint16_t)(p[2] << 8 | p[1]);
    size_t actual = 0;
    out[3] = UR_STALL;
    if (usb->fd < 0) goto send;
    switch (request) {
    case 0x8006: /* GET DESCRIPTOR */
        if (index) break;
        if (value == 0x0100) {
            memcpy(data, device, sizeof(device));
            actual = sizeof(device);
        } else if (value == 0x0200) {
            memcpy(data, configuration, sizeof(configuration));
            actual = sizeof(configuration);
        } else if (value == 0x0300) {
            memcpy(data, language, sizeof(language));
            actual = sizeof(language);
        } else {
            break;
        }
        out[3] = 0;
        break;
    case 0x8000: /* GET STATUS (device) */
    case 0x8100: /* GET STATUS (interface) */
    case 0x8200: /* GET STATUS (endpoint) */
        if (value) break;
        if (request == 0x8200 && (index == CD_EP_IN || index == CD_EP_OUT)) {
            data[0] = usb->phase == CD_RESET_REQUIRED;
        } else if (index) {
            break;
        }
        out[3] = 0;
        actual = 2;
        break;
    case 0x0201: /* CLEAR FEATURE (ENDPOINT_HALT) */
        if (value == 0 && want == 0 && (index == CD_EP_IN || index == CD_EP_OUT))
            out[3] = 0;
        break;
    case 0xa1fe: /* Mass Storage Get Max LUN */
        if (value || index || want != 1) break;
        out[3] = 0;
        actual = 1;
        break;
    case 0x21ff: /* Mass Storage Bulk-Only Reset */
        if (value || index || want) break;
        cd_reset(usb);
        out[3] = 0;
        break;
    }

send:
    if (actual > want) actual = want;
    spice_put16(out + 8, (uint16_t)actual);
    return usb_send(s, UR_CONTROL, id, out, UR_CTRL_SIZE + actual);
}

static uint16_t
cd_get16(const unsigned char *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t
cd_get32(const unsigned char *p)
{
    return (uint32_t)cd_get16(p) << 16 | cd_get16(p + 2);
}

static void
cd_put16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)(value >> 8);
    p[1] = (unsigned char)value;
}

static void
cd_put32(unsigned char *p, uint32_t value)
{
    cd_put16(p, (uint16_t)(value >> 16));
    cd_put16(p + 2, (uint16_t)value);
}

static void
cd_fail(struct spice_usb *usb, unsigned char key, unsigned char asc, unsigned char ascq)
{
    usb->command_status = 1;
    usb->sense_key = key;
    usb->sense_asc = asc;
    usb->sense_ascq = ascq;
}

static bool
cd_toc_address(unsigned char *p, uint32_t lba, bool msf)
{
    if (!msf) {
        cd_put32(p, lba);
        return true;
    }
    uint64_t frames = (uint64_t)lba + 150;
    if (frames / (60 * 75) > 255) return false;
    p[1] = (unsigned char)(frames / (60 * 75));
    p[2] = (unsigned char)(frames / 75 % 60);
    p[3] = (unsigned char)(frames % 75);
    return true;
}

static size_t
cd_toc(struct spice_usb *usb, const unsigned char *cdb)
{
    unsigned char *p = usb->reply;
    unsigned char format = cdb[2] & 15;
    bool msf = (cdb[1] & 2) != 0;
    if (format > 1 || (cdb[6] > 1 && (format != 0 || cdb[6] != 0xaa))) return 0;

    p[2] = 1;
    p[3] = 1;
    size_t len = 4;
    if (cdb[6] != 0xaa) {
        p[len + 1] = 0x14;
        p[len + 2] = 1;
        (void)cd_toc_address(p + len + 4, 0, msf);
        len += 8;
    }
    if (!format) {
        p[len + 1] = 0x14;
        p[len + 2] = 0xaa;
        if (!cd_toc_address(p + len + 4, usb->blocks, msf)) return 0;
        len += 8;
    }
    cd_put16(p, (uint16_t)(len - 2));
    return len;
}

static size_t
cd_modes(struct spice_usb *usb, const unsigned char *cdb)
{
    unsigned char *p = usb->reply;
    bool long_header = cdb[0] == 0x5a;
    unsigned char page = cdb[2] & 0x3f;
    size_t header = long_header ? 8 : 4;
    if (cdb[3] || (page != 0x2a && page != 0x3f)) return 0;

    /* MMC capabilities: tray loader, no recording or audio playback. */
    p[header] = 0x2a;
    p[header + 1] = 18;
    if ((cdb[2] >> 6) != 1) p[header + 6] = 0x20;
    size_t len = header + 20;
    if (long_header) {
        cd_put16(p, (uint16_t)(len - 2));
        p[3] = 0x80;
    } else {
        p[0] = (unsigned char)(len - 1);
        p[2] = 0x80;
    }
    return len;
}

static void
cd_response(struct spice_usb *usb, const unsigned char *cdb, unsigned int cdb_len)
{
    unsigned char *p = usb->reply;
    size_t len = 0, allocation = sizeof(usb->reply);

    /* CBW validation established a padded 16-byte backing array. Still
     * reject commands whose declared CDB length omits required fields. */
    unsigned char op = cdb[0];
    unsigned int group = op >> 5;
    unsigned int required = group == 0 ? 6 : group <= 2 ? 10 : group == 5 ? 12 : 16;
    if (cdb_len < required) goto illegal;
    memset(p, 0, sizeof(usb->reply));
    switch (op) {
    case 0x00: /* TEST UNIT READY */
    case 0x1e: /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x35: /* SYNCHRONIZE CACHE: there is nothing to write. */
        break;
    case 0x03: /* REQUEST SENSE */
        allocation = cdb[4];
        if (cdb[1] & 1) {
            p[0] = 0x72;
            p[1] = usb->sense_key;
            p[2] = usb->sense_asc;
            p[3] = usb->sense_ascq;
            len = 8;
        } else {
            p[0] = 0x70;
            p[2] = usb->sense_key;
            p[7] = 10;
            p[12] = usb->sense_asc;
            p[13] = usb->sense_ascq;
            len = 18;
        }
        usb->sense_key = 0;
        usb->sense_asc = 0;
        usb->sense_ascq = 0;
        break;
    case 0x12: /* INQUIRY */
        allocation = cd_get16(cdb + 3);
        p[0] = 0x05; /* CD/DVD peripheral. */
        if (cdb[1] & 1) {
            if (cdb[2]) goto illegal;
            p[3] = 1; /* Supported VPD pages: this page only. */
            len = 5;
        } else {
            if (cdb[2]) goto illegal;
            p[1] = 0x80;
            p[2] = 5;
            p[3] = 2;
            p[4] = 31;
            memcpy(p + 8, "SNAJPA  USB CD-ROM      1.0 ", 28);
            len = 36;
        }
        break;
    case 0x1b: /* START STOP UNIT */
        if ((cdb[4] & 3) == 2) cd_fail(usb, 5, 0x53, 2);
        break;
    case 0x1a: /* MODE SENSE (6) */
    case 0x5a: /* MODE SENSE (10) */
        allocation = op == 0x1a ? cdb[4] : cd_get16(cdb + 7);
        len = cd_modes(usb, cdb);
        if (!len) goto illegal;
        break;
    case 0x25: /* READ CAPACITY (10) */
        cd_put32(p, usb->blocks - 1);
        cd_put32(p + 4, CD_SECTOR);
        len = 8;
        break;
    case 0x28: /* READ (10) */
    case 0xa8: { /* READ (12) */
        uint32_t lba = cd_get32(cdb + 2);
        uint32_t blocks = op == 0x28 ? cd_get16(cdb + 7) : cd_get32(cdb + 6);
        if (!blocks) break;
        if (lba >= usb->blocks || blocks > usb->blocks - lba) {
            cd_fail(usb, 5, 0x21, 0);
            break;
        }
        usb->disk_pos = (uint64_t)lba * CD_SECTOR;
        usb->disk_len = (uint64_t)blocks * CD_SECTOR;
        break;
    }
    case 0x43: /* READ TOC/PMA/ATIP */
        allocation = cd_get16(cdb + 7);
        len = cd_toc(usb, cdb);
        if (!len) goto illegal;
        break;
    case 0x46: /* GET CONFIGURATION: current profile and its profile list. */
        if ((cdb[1] & 3) == 3) goto illegal;
        allocation = cd_get16(cdb + 7);
        p[7] = 8;
        len = 8;
        if (cd_get16(cdb + 2) == 0) {
            p[10] = 3;
            p[11] = 4;
            p[13] = 8;
            p[14] = 1;
            len = 16;
        }
        cd_put32(p, (uint32_t)(len - 4));
        break;
    case 0x4a: /* GET EVENT STATUS NOTIFICATION (polling only) */
        if (!(cdb[1] & 1)) goto illegal;
        allocation = cd_get16(cdb + 7);
        p[3] = 0x10;
        if (cdb[4] & 0x10) {
            p[1] = 6;
            p[2] = 4;
            p[5] = 2;
            len = 8;
        } else {
            p[1] = 2;
            p[2] = 0x80;
            len = 4;
        }
        break;
    case 0x51: /* READ DISC INFORMATION: one closed, non-erasable session. */
        if (cdb[1] & 7) goto illegal;
        allocation = cd_get16(cdb + 7);
        p[1] = 32;
        p[2] = 0x0e;
        memset(p + 3, 1, 4);
        memset(p + 16, 0xff, 8);
        len = 34;
        break;
    case 0x0a: /* WRITE (6) */
    case 0x2a: /* WRITE (10) */
    case 0xaa: /* WRITE (12) */
    case 0x8a: /* WRITE (16) */
    case 0x2e: /* WRITE AND VERIFY (10) */
    case 0xae: /* WRITE AND VERIFY (12) */
        cd_fail(usb, 7, 0x27, 0);
        break;
    default:
        cd_fail(usb, 5, 0x20, 0);
        break;
    }
    usb->reply_len = (uint32_t)(len < allocation ? len : allocation);
    return;

illegal:
    cd_fail(usb, 5, 0x24, 0);
}

static bool
cd_command(struct spice_usb *usb, const unsigned char *cbw, uint32_t len)
{
    if (len != CD_CBW_SIZE || spice_get32(cbw) != 0x43425355 ||
        (cbw[12] & 0x7f) || cbw[13] || !cbw[14] || cbw[14] > 16)
        return false;

    usb->tag = spice_get32(cbw + 4);
    usb->residue = spice_get32(cbw + 8);
    usb->command_status = 0;
    usb->reply_len = 0;
    usb->reply_pos = 0;
    usb->disk_len = 0;
    cd_response(usb, cbw + 15, cbw[14]);

    uint64_t expected = usb->disk_len + usb->reply_len;
    if (!usb->residue) {
        if (expected) usb->command_status = 2;
        usb->phase = CD_STATUS;
    } else if (cbw[12] & 0x80) {
        if (expected > usb->residue) usb->command_status = 2;
        usb->phase = CD_DATA_IN;
    } else {
        /* Consume the host's data phase without writing anything. Retain the
         * full residue and the command's DATA PROTECT / ILLEGAL REQUEST sense. */
        if (!usb->command_status) cd_fail(usb, 5, 0x24, 0);
        usb->discard = usb->residue;
        usb->phase = CD_DISCARD_OUT;
    }
    return true;
}

static size_t
bulk_header_size(const struct spice_usb *usb)
{
    return usb->caps & UR_CAP_BULK32 ? 10 : 8;
}

static size_t
bulk_header(const struct spice_usb *usb, unsigned char *out, const unsigned char *in,
    unsigned char status, uint32_t actual)
{
    size_t size = bulk_header_size(usb);
    out[0] = in[0];
    out[1] = status;
    spice_put16(out + 2, (uint16_t)actual);
    memcpy(out + 4, in + 4, 4);
    if (size == 10) spice_put16(out + 8, (uint16_t)(actual >> 16));
    return size;
}

static bool
bulk_ack(struct snag_spice *s, uint64_t id, const unsigned char *p,
    unsigned char status, uint32_t actual)
{
    unsigned char out[10];
    size_t hdr = bulk_header(s->usb, out, p, status, actual);
    return usb_send(s, UR_BULK, id, out, hdr);
}

static bool
cd_read(int fd, void *target, size_t len, uint64_t offset)
{
    unsigned char *p = target;
    while (len) {
        ssize_t got = snag_pread(fd, p, len, (int64_t)offset);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        p += got;
        len -= (size_t)got;
        offset += (uint64_t)got;
    }
    return true;
}

static bool
cd_data_in(struct snag_spice *s, uint64_t id, const unsigned char *p, uint32_t want)
{
    struct spice_usb *usb = s->usb;
    uint64_t available = usb->disk_len ? usb->disk_len : usb->reply_len - usb->reply_pos;
    uint32_t actual = want < usb->residue ? want : usb->residue;
    if (actual > available) actual = (uint32_t)available;

    unsigned char local[16 + 10 + sizeof(usb->reply)];
    size_t prefix = usb_header_size(usb) + bulk_header_size(usb);
    unsigned char *out = actual <= sizeof(usb->reply) ? local : malloc(prefix + actual);
    if (!out) return false;
    if (actual && usb->disk_len) {
        if (cd_read(usb->fd, out + prefix, actual, usb->disk_pos)) {
            usb->disk_pos += actual;
            usb->disk_len -= actual;
        } else {
            cd_fail(usb, 3, 0x11, 0);
            actual = 0;
        }
    } else if (actual) {
        memcpy(out + prefix, usb->reply + usb->reply_pos, actual);
        usb->reply_pos += actual;
    }

    usb->residue -= actual;
    /* If the host still expects data and this packet was full, the next IN
     * receives the remaining data (or the zero-length end of the data phase). */
    if (!usb->residue || actual < want) usb->phase = CD_STATUS;
    size_t hdr = usb_header(usb, out, UR_BULK, id, bulk_header_size(usb) + actual);
    (void)bulk_header(usb, out + hdr, p, 0, actual);
    bool ok = spice_usb_send(s, out, prefix + actual);
    if (out != local) free(out);
    return ok;
}

static bool
cd_status(struct snag_spice *s, uint64_t id, const unsigned char *p)
{
    struct spice_usb *usb = s->usb;
    unsigned char out[10 + CD_CSW_SIZE];
    size_t hdr = bulk_header(usb, out, p, 0, CD_CSW_SIZE);
    unsigned char *csw = out + hdr;
    spice_put32(csw, 0x53425355);
    spice_put32(csw + 4, usb->tag);
    spice_put32(csw + 8, usb->residue);
    csw[12] = usb->command_status;
    usb->phase = usb->command_status == 2 ? CD_RESET_REQUIRED : CD_COMMAND;
    return usb_send(s, UR_BULK, id, out, hdr + CD_CSW_SIZE);
}

static bool
usb_bulk(struct snag_spice *s, uint64_t id, const unsigned char *p, size_t len)
{
    struct spice_usb *usb = s->usb;
    size_t hdr = bulk_header_size(usb);
    bool input = (p[0] & 0x80) != 0;
    uint32_t want = spice_get16(p + 2);
    if (hdr == 10) want |= (uint32_t)spice_get16(p + 8) << 16;
    if (want > SNAG_UR_DATA_MAX || len != hdr + (input ? 0 : want)) return false;
    if (!usb->config || usb->fd < 0 || p[0] != (input ? CD_EP_IN : CD_EP_OUT) ||
        spice_get32(p + 4)) {
        return bulk_ack(s, id, p, UR_STALL, 0);
    }

    switch (usb->phase) {
    case CD_COMMAND:
        if (!input && cd_command(usb, p + hdr, want)) return bulk_ack(s, id, p, 0, want);
        break;
    case CD_DATA_IN:
        if (input) return cd_data_in(s, id, p, want);
        break;
    case CD_DISCARD_OUT:
        if (!input && want <= usb->discard) {
            usb->discard -= want;
            if (!usb->discard) usb->phase = CD_STATUS;
            return bulk_ack(s, id, p, 0, want);
        }
        break;
    case CD_STATUS:
        if (input && want >= CD_CSW_SIZE) return cd_status(s, id, p);
        break;
    case CD_RESET_REQUIRED:
        break;
    }
    usb->phase = CD_RESET_REQUIRED;
    return bulk_ack(s, id, p, UR_STALL, 0);
}

static bool
usb_dispatch(struct snag_spice *s, uint32_t type, uint64_t id, const unsigned char *p, size_t len)
{
    struct spice_usb *usb = s->usb;
    switch (type) {
    case UR_HELLO:
        usb->greeted = true;
        if (len >= UR_VERSION_SIZE + 4) usb->caps = spice_get32(p + UR_VERSION_SIZE) & UR_CAPS;
        return usb->fd < 0 || usb_attach(s);
    case UR_RESET:
        usb->config = 0;
        cd_reset(usb);
        return true;
    case UR_CANCEL:
        /* Responses are queued synchronously; the guest discards replies
         * for cancelled IDs. There is no outstanding host I/O to cancel. */
        return true;
    case UR_SET_CONFIG:
    case UR_GET_CONFIG: {
        unsigned char status = usb->fd < 0 ? UR_STALL : 0;
        if (type == UR_SET_CONFIG && !status) {
            if (p[0] > 1) {
                status = UR_STALL;
            } else {
                usb->config = p[0];
                cd_reset(usb);
            }
        }
        const unsigned char reply[] = {status, usb->config};
        return usb_send(s, UR_CONFIG_STATUS, id, reply, sizeof(reply));
    }
    case UR_SET_ALT:
    case UR_GET_ALT: {
        unsigned char status = !usb->config || p[0] || (type == UR_SET_ALT && p[1]) ?
            UR_STALL : 0;
        const unsigned char reply[] = {status, p[0], 0};
        return usb_send(s, UR_ALT_STATUS, id, reply, sizeof(reply));
    }
    case UR_CONTROL:
        return usb_control(s, id, p, len);
    case UR_BULK:
        return usb_bulk(s, id, p, len);
    }
    return false;
}

static bool
usb_frame_valid(const struct spice_usb *usb, uint32_t type, size_t len)
{
    if (!usb->greeted) {
        return type == UR_HELLO && len >= UR_VERSION_SIZE &&
            len <= UR_VERSION_SIZE + 32 * 4 && (len - UR_VERSION_SIZE) % 4 == 0;
    }
    switch (type) {
    case UR_RESET:
    case UR_GET_CONFIG:
    case UR_CANCEL:
        return len == 0;
    case UR_SET_CONFIG:
    case UR_GET_ALT:
        return len == 1;
    case UR_SET_ALT:
        return len == 2;
    case UR_CONTROL:
        return len >= UR_CTRL_SIZE && len <= UR_CTRL_SIZE + UINT16_MAX;
    case UR_BULK:
        return len >= bulk_header_size(usb) && len <= bulk_header_size(usb) + SNAG_UR_DATA_MAX;
    }
    return false;
}

static void
usb_feed(struct spice_usb *usb, const unsigned char **p, size_t *len, size_t target)
{
    size_t take = target - usb->received;
    if (take > *len) take = *len;
    if (usb->received < sizeof(usb->frame)) {
        size_t keep = sizeof(usb->frame) - usb->received;
        memcpy(usb->frame + usb->received, *p, take < keep ? take : keep);
    }
    usb->received += take;
    *p += take;
    *len -= take;
}

bool
spice_usb_data(struct snag_spice *s, const unsigned char *data, size_t len)
{
    struct spice_usb *usb = s->usb;
    if (!usb) return false;
    while (len) {
        size_t header = usb_header_size(usb);
        if (!usb->frame_size) {
            usb_feed(usb, &data, &len, header);
            if (usb->received < header) break;
            uint32_t type = spice_get32(usb->frame);
            size_t size = spice_get32(usb->frame + 4);
            if (!usb_frame_valid(usb, type, size)) return false;
            usb->frame_size = header + size;
        }
        usb_feed(usb, &data, &len, usb->frame_size);
        if (usb->received < usb->frame_size) break;

        uint64_t id = header == 16 ? spice_get64(usb->frame + 8) : spice_get32(usb->frame + 8);
        uint32_t type = spice_get32(usb->frame);
        size_t size = usb->frame_size - header;
        usb->received = 0;
        usb->frame_size = 0;
        if (!usb_dispatch(s, type, id, usb->frame + header, size)) return false;
    }
    return true;
}

bool
spice_usb_start(struct snag_spice *s)
{
    unsigned char hello[UR_VERSION_SIZE + 4] = "snajpagent USB CD-ROM";
    if (s->usb) return false;
    s->usb = calloc(1, sizeof(*s->usb));
    if (!s->usb) return false;
    s->usb->fd = -1;
    spice_put32(hello + UR_VERSION_SIZE, UR_CAPS);
    if (usb_send(s, UR_HELLO, 0, hello, sizeof(hello))) return true;
    spice_usb_free(s);
    return false;
}

void
spice_usb_free(struct snag_spice *s)
{
    if (!s->usb) return;
    if (s->usb->fd >= 0) close(s->usb->fd);
    free(s->usb);
    s->usb = NULL;
}

bool
snag_spice_cd(struct snag_spice *s, const char *path)
{
    struct spice_usb *usb = s->usb;
    if (!usb) return false;
    if (!path) {
        if (usb->fd < 0) return false;
        if (usb->greeted && !usb_send(s, UR_DISCONNECT, 0, NULL, 0)) return false;
        close(usb->fd);
        usb->fd = -1;
        usb->config = 0;
        cd_reset(usb);
        s->slots++;
        return true;
    }
    if (usb->fd >= 0 || s->slots <= 0 || !snag_path_root_len(path)) return false;

    /* Revalidate on the very descriptor later used for every SCSI read. */
    int fd = snag_open_inspect_path("/", path);
    if (fd < 0) return false;
    snag_file_info st;
    unsigned char id[5];
    if (snag_fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 17 * CD_SECTOR ||
        (uint64_t)st.st_size / CD_SECTOR > UINT32_MAX ||
        !cd_read(fd, id, sizeof(id), 16 * CD_SECTOR + 1) ||
        (memcmp(id, "CD001", 5) && memcmp(id, "BEA01", 5))) {
        close(fd);
        return false;
    }

    usb->fd = fd;
    usb->blocks = (uint32_t)((uint64_t)st.st_size / CD_SECTOR);
    cd_reset(usb);
    if (usb->greeted && !usb_attach(s)) {
        close(fd);
        usb->fd = -1;
        return false;
    }
    s->slots--;
    return true;
}
