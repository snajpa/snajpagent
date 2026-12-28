/* SPDX-License-Identifier: GPL-2.0-only */
#include "vnc_rfb.h"

#include <mbedtls/aes.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/des.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define SNAG_RFB_MAX_PIXELS (64u * 1024u * 1024u)
#define SNAG_RFB_THUMBNAIL 1600u

enum {
    SNAG_RFB_RAW = 0,
    SNAG_RFB_ZLIB = 6,
    SNAG_RFB_VNCAUTH = 2,
    SNAG_RFB_ARD = 33
};

static int
rfb_error(struct snag_rfb *rfb, const char *message)
{
    rfb->error = message;
    return -1;
}

static uint16_t
get16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static uint32_t
get32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void
put16(unsigned char *p, uint16_t n)
{
    p[0] = (unsigned char)(n >> 8);
    p[1] = (unsigned char)n;
}

static void
put32(unsigned char *p, uint32_t n)
{
    put16(p, (uint16_t)(n >> 16));
    put16(p + 2, (uint16_t)n);
}

static int
skip_bytes(struct snag_rfb *rfb, uint32_t len)
{
    unsigned char buf[4096];
    while (len) {
        size_t n = len < sizeof(buf) ? len : sizeof(buf);
        if (rfb->read(rfb->opaque, buf, n) < 0) return -1;
        len -= (uint32_t)n;
    }
    return 0;
}

static unsigned char
reverse_bits(unsigned char c)
{
    c = (unsigned char)(((c & 0x55u) << 1) | ((c >> 1) & 0x55u));
    c = (unsigned char)(((c & 0x33u) << 2) | ((c >> 2) & 0x33u));
    return (unsigned char)(c << 4 | c >> 4);
}

static int
vnc_auth(struct snag_rfb *rfb, const char *password)
{
    unsigned char key[8] = {0};
    unsigned char challenge[16];
    unsigned char reply[16];
    if (rfb->read(rfb->opaque, challenge, sizeof(challenge)) < 0) return -1;

    for (size_t i = 0; password[i]; ++i) key[i] = reverse_bits((unsigned char)password[i]);
    mbedtls_des_context des;
    mbedtls_des_init(&des);
    int rc = mbedtls_des_setkey_enc(&des, key);
    if (!rc) rc = mbedtls_des_crypt_ecb(&des, challenge, reply);
    if (!rc) rc = mbedtls_des_crypt_ecb(&des, challenge + 8, reply + 8);
    mbedtls_des_free(&des);
    mbedtls_platform_zeroize(key, sizeof(key));
    if (rc) return rfb_error(rfb, "Cannot prepare VNC authentication");
    return rfb->write(rfb->opaque, reply, sizeof(reply));
}

static int
ard_reply(const unsigned char *der, size_t der_size, const char *user, const char *password,
    unsigned char reply[398])
{
    unsigned char credentials[128] = {0};
    unsigned char key[16];
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context random;
    mbedtls_pk_context rsa;
    mbedtls_aes_context aes;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&random);
    mbedtls_pk_init(&rsa);
    mbedtls_aes_init(&aes);

    /* Apple RSA1 uses PKCS#1 v1.5 to wrap a fresh AES key. The credentials
     * occupy two 64-byte, NUL-terminated fields encrypted with AES-128-ECB. */
    const unsigned char label[] = "snajpagent RFB Apple RSA1";
    int rc = -1;
    size_t written = 0;
    if (mbedtls_pk_parse_public_key(&rsa, der, der_size) != 0 ||
        !mbedtls_pk_can_do(&rsa, MBEDTLS_PK_RSA) || mbedtls_pk_get_len(&rsa) != 256u ||
        mbedtls_ctr_drbg_seed(&random, mbedtls_entropy_func, &entropy, label, sizeof(label)) != 0 ||
        mbedtls_ctr_drbg_random(&random, key, sizeof(key)) != 0 ||
        mbedtls_ctr_drbg_random(&random, credentials, sizeof(credentials)) != 0 ||
        mbedtls_aes_setkey_enc(&aes, key, 128) != 0) goto out;

    memcpy(credentials, user, strlen(user) + 1);
    memcpy(credentials + 64, password, strlen(password) + 1);
    put32(reply, 0x0000018a);
    memcpy(reply + 4, "\x01\x00RSA1", 6);
    put16(reply + 10, 1);
    for (size_t i = 0; i < sizeof(credentials); i += 16) {
        if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, credentials + i,
                reply + 12 + i) != 0) goto out;
    }
    put16(reply + 140, 1);
    if (mbedtls_pk_encrypt(&rsa, key, sizeof(key), reply + 142, &written, 256,
            mbedtls_ctr_drbg_random, &random) == 0 && written == 256) rc = 0;
out:
    mbedtls_platform_zeroize(credentials, sizeof(credentials));
    mbedtls_platform_zeroize(key, sizeof(key));
    mbedtls_aes_free(&aes);
    mbedtls_pk_free(&rsa);
    mbedtls_ctr_drbg_free(&random);
    mbedtls_entropy_free(&entropy);
    return rc;
}

static int
ard_auth(struct snag_rfb *rfb, const char *user, const char *password)
{
    const unsigned char request[] = {0, 0, 0, 10, 1, 0, 'R', 'S', 'A', '1', 0, 0, 0, 0};
    unsigned char header[10];
    unsigned char der[512];
    unsigned char reply[398];
    if (rfb->write(rfb->opaque, request, sizeof(request)) < 0 ||
        rfb->read(rfb->opaque, header, sizeof(header)) < 0) return -1;
    uint32_t len = get32(header + 6);
    if (!len || len > sizeof(der)) return rfb_error(rfb, "Invalid Apple VNC public key");
    if (rfb->read(rfb->opaque, der, len) < 0 || skip_bytes(rfb, 1) < 0) return -1;
    if (ard_reply(der, len, user, password, reply) < 0) {
        return rfb_error(rfb, "Cannot prepare Apple VNC authentication");
    }
    if (rfb->write(rfb->opaque, reply, sizeof(reply)) < 0) return -1;
    return skip_bytes(rfb, 4);
}

static int
security(struct snag_rfb *rfb, unsigned int minor, const char *user, const char *password)
{
    unsigned char data[255];
    unsigned char method = user ? SNAG_RFB_ARD : SNAG_RFB_VNCAUTH;
    const char *missing = user ? "Server does not offer Apple VNC authentication" :
        "Server does not offer classic VNC password authentication";
    if (minor == 3) {
        if (rfb->read(rfb->opaque, data, 4) < 0) return -1;
        if (get32(data) != method) return rfb_error(rfb, missing);
    } else {
        if (rfb->read(rfb->opaque, data, 1) < 0) return -1;
        size_t n = data[0];
        if (!n) return rfb_error(rfb, "VNC server rejected the connection");
        if (rfb->read(rfb->opaque, data, n) < 0) return -1;
        if (!memchr(data, method, n)) return rfb_error(rfb, missing);
        if (rfb->write(rfb->opaque, &method, 1) < 0) return -1;
    }
    int rc = user ? ard_auth(rfb, user, password) : vnc_auth(rfb, password);
    if (rc < 0 || rfb->read(rfb->opaque, data, 4) < 0) return -1;
    if (get32(data)) {
        return rfb_error(rfb, "VNC authentication rejected; check the configured account and "
            "password file");
    }
    return 0;
}

int
snag_rfb_connect(struct snag_rfb *rfb, const char *user, const char *password)
{
    unsigned char banner[12];
    unsigned char shared = 1;
    unsigned char init[24];
    if (rfb->read(rfb->opaque, banner, sizeof(banner)) < 0) return -1;
    if (memcmp(banner, "RFB 003.", 8) || banner[11] != '\n' ||
        strspn((const char[4]){(char)banner[8], (char)banner[9], (char)banner[10], 0},
            "0123456789") != 3u) return rfb_error(rfb, "Unsupported VNC protocol version");
    unsigned int offered = (banner[8] - '0') * 100u + (banner[9] - '0') * 10u +
        (banner[10] - '0');
    if (offered < 3) return rfb_error(rfb, "Unsupported VNC protocol version");
    unsigned int minor = offered >= 8 ? 8 : offered >= 7 ? 7 : 3;
    banner[8] = banner[9] = '0';
    banner[10] = (unsigned char)('0' + minor);
    if (rfb->write(rfb->opaque, banner, sizeof(banner)) < 0 ||
        security(rfb, minor, user, password) < 0 ||
        rfb->write(rfb->opaque, &shared, 1) < 0 ||
        rfb->read(rfb->opaque, init, sizeof(init)) < 0) return -1;

    rfb->width = get16(init);
    rfb->height = get16(init + 2);
    if (!rfb->width || !rfb->height || (size_t)rfb->width * rfb->height > SNAG_RFB_MAX_PIXELS) {
        return rfb_error(rfb, "Invalid desktop dimensions or frame exceeds 256 MiB");
    }
    if (skip_bytes(rfb, get32(init + 20)) < 0) return -1;

    /* Retain native 32-bit RGB layouts, including Apple's native byte order. */
    unsigned int r = init[14];
    unsigned int g = init[15];
    unsigned int b = init[16];
    if (init[4] == 32 && init[5] >= 24 && (init[7] & 1) && get16(init + 8) == 255 &&
        get16(init + 10) == 255 && get16(init + 12) == 255 && r != g && g != b && b != r &&
        r <= 24 && g <= 24 && b <= 24 && (r | g | b) % 8 == 0) {
        bool big = init[6] & 1;
        rfb->red = big ? 3 - r / 8 : r / 8;
        rfb->green = big ? 3 - g / 8 : g / 8;
        rfb->blue = big ? 3 - b / 8 : b / 8;
    } else {
        const unsigned char rgba[] = {0, 0, 0, 0, 32, 24, 0, 1, 0, 255, 0, 255, 0, 255,
            0, 8, 16, 0, 0, 0};
        rfb->red = 0;
        rfb->green = 1;
        rfb->blue = 2;
        if (rfb->write(rfb->opaque, rgba, sizeof(rgba)) < 0) return -1;
    }
    unsigned char encodings[] = {2, 0, 0, 1, 0, 0, 0, SNAG_RFB_ZLIB};
    return rfb->write(rfb->opaque, encodings, sizeof(encodings));
}

int
snag_rfb_click(struct snag_rfb *rfb, uint16_t x, uint16_t y)
{
    if (x >= rfb->width || y >= rfb->height) return rfb_error(rfb, "Click is outside the desktop");
    unsigned char events[18] = {0};
    for (size_t off = 0; off < sizeof(events); off += 6) {
        events[off] = 5;
        events[off + 1] = off == 6;
        put16(events + off + 2, x);
        put16(events + off + 4, y);
    }
    return rfb->write(rfb->opaque, events, sizeof(events));
}

struct keysym_name {
    const char *name;
    uint32_t code;
};

struct keysym_char {
    uint32_t scalar, code;
};

#include "vnc_keys.inc"

static int
compare_char(const void *scalar, const void *entry)
{
    uint32_t a = *(const uint32_t *)scalar;
    uint32_t b = ((const struct keysym_char *)entry)->scalar;
    return a < b ? -1 : a > b;
}

static uint32_t
character_keysym(uint32_t scalar)
{
    if (scalar >= 0x20 && scalar <= 0x7e) return scalar;
    const struct keysym_char *entry = bsearch(&scalar, keysym_characters,
        sizeof(keysym_characters) / sizeof(*keysym_characters), sizeof(*keysym_characters),
        compare_char);
    return entry ? entry->code : 0;
}

static uint32_t
chord_keysym(const char *text, size_t len)
{
    if (!len) return 0;
    uint32_t scalar;
    if (snag_utf8_decode((const unsigned char *)text, len, &scalar) == len) {
        return character_keysym(scalar);
    }
    const struct keysym_name aliases[] = {
        {"Alt", 0xffe9}, {"Backspace", 0xff08}, {"Cmd", 0xffeb}, {"Ctrl", 0xffe3},
        {"Del", 0xffff}, {"Esc", 0xff1b}, {"Shift", 0xffe1}, {"Super", 0xffeb}
    };
    for (size_t i = 0; i < sizeof(aliases) / sizeof(*aliases); ++i) {
        if (strlen(aliases[i].name) == len && !memcmp(aliases[i].name, text, len)) {
            return aliases[i].code;
        }
    }
    for (size_t i = 0; i < sizeof(keysym_names) / sizeof(*keysym_names); ++i) {
        if (strlen(keysym_names[i].name) == len && !memcmp(keysym_names[i].name, text, len)) {
            return keysym_names[i].code;
        }
    }
    return 0;
}

static int
send_key(struct snag_rfb *rfb, uint32_t code, bool down)
{
    unsigned char event[8] = {4, down, 0, 0};
    put32(event + 4, code);
    return rfb->write(rfb->opaque, event, sizeof(event));
}

int
snag_rfb_key(struct snag_rfb *rfb, const char *text)
{
    /* Resolve the entire chord before sending any key-down. */
    size_t count = 1;
    for (const char *p = text; *p; ++p) {
        if (*p == '+') ++count;
    }
    uint32_t *codes = malloc(count * sizeof(*codes));
    if (!codes) return rfb_error(rfb, "Cannot allocate VNC input");
    int rc = -1;
    for (size_t i = 0; i < count; ++i) {
        size_t len = strcspn(text, "+");
        codes[i] = chord_keysym(text, len);
        if (!codes[i]) {
            rfb_error(rfb, "Unknown VNC key name");
            goto out;
        }
        if (i + 1 < count) text += len + 1;
    }
    for (size_t i = 0; i < count; ++i) {
        if (send_key(rfb, codes[i], true) < 0) goto out;
    }
    for (size_t i = count; i > 0; --i) {
        if (send_key(rfb, codes[i - 1], false) < 0) goto out;
    }
    rc = 0;
out:
    free(codes);
    return rc;
}

int
snag_rfb_type(struct snag_rfb *rfb, const char *text)
{
    /* A bad character must not leave the valid prefix typed. */
    size_t size = strlen(text);
    for (unsigned int pass = 0; pass < 2; ++pass) {
        for (size_t off = 0; off < size;) {
            uint32_t scalar;
            size_t len = snag_utf8_decode((const unsigned char *)text + off, size - off, &scalar);
            uint32_t code = len ? character_keysym(scalar) : 0;
            if (!code) return rfb_error(rfb, "Unsupported VNC text character");
            if (pass && (send_key(rfb, code, true) < 0 || send_key(rfb, code, false) < 0)) {
                return -1;
            }
            off += len;
        }
    }
    return 0;
}

struct rfb_frame {
    unsigned char *pixels;
    size_t missing;
    z_stream z;
    bool z_active;
};

struct rfb_rect {
    struct rfb_frame *frame;
    unsigned char input[8192];
    uint32_t compressed;
    bool ended;
};

static int
frame_request(struct snag_rfb *rfb, uint16_t width, uint16_t height)
{
    unsigned char request[10] = {3};
    put16(request + 6, width);
    put16(request + 8, height);
    return rfb->write(rfb->opaque, request, sizeof(request));
}

static int
inflate_rect(struct snag_rfb *rfb, struct rfb_rect *rect, void *data, unsigned int size,
    bool finish)
{
    z_stream *z = &rect->frame->z;
    z->next_out = data;
    z->avail_out = size;
    while (z->avail_out && !rect->ended) {
        if (!z->avail_in && rect->compressed) {
            size_t n = rect->compressed < sizeof(rect->input) ?
                rect->compressed : sizeof(rect->input);
            if (rfb->read(rfb->opaque, rect->input, n) < 0) return -1;
            rect->compressed -= (uint32_t)n;
            z->next_in = rect->input;
            z->avail_in = (unsigned int)n;
        }
        unsigned int before = z->avail_in;
        unsigned int output = z->avail_out;
        int rc = inflate(z, Z_NO_FLUSH);
        if (rc == Z_STREAM_END) {
            if (z->avail_in || rect->compressed || inflateReset(z) != Z_OK) break;
            rect->ended = true;
        } else if (rc != Z_OK && rc != Z_BUF_ERROR) {
            break;
        } else if (z->avail_out == output && z->avail_in == before) {
            if (finish && !before && !rect->compressed && z->avail_out == size) return 0;
            break;
        }
    }
    if (rect->ended || !z->avail_out) {
        if (finish ? z->avail_out == size : z->avail_out == 0) return 0;
    }
    return rfb_error(rfb, "Invalid compressed VNC rectangle");
}

static int
read_rectangle(struct snag_rfb *rfb, struct rfb_frame *frame, unsigned char *row)
{
    unsigned char header[12];
    if (rfb->read(rfb->opaque, header, sizeof(header)) < 0) return -1;
    unsigned int x = get16(header);
    unsigned int y = get16(header + 2);
    unsigned int width = get16(header + 4);
    unsigned int height = get16(header + 6);
    if (!width || !height || x + width > rfb->width || y + height > rfb->height) {
        return rfb_error(rfb, "Invalid VNC rectangle bounds");
    }

    uint32_t encoding = get32(header + 8);
    struct rfb_rect rect = {.frame = frame};
    if (encoding == SNAG_RFB_ZLIB) {
        if (rfb->read(rfb->opaque, header, 4) < 0) return -1;
        rect.compressed = get32(header);
        if (!frame->z_active) {
            if (inflateInit(&frame->z) != Z_OK) return rfb_error(rfb, "Cannot decode VNC frame");
            frame->z_active = true;
        }
    } else if (encoding != SNAG_RFB_RAW) {
        return rfb_error(rfb, "Unsupported VNC rectangle encoding");
    }

    for (unsigned int j = 0; j < height; ++j) {
        int rc = encoding == SNAG_RFB_RAW ? rfb->read(rfb->opaque, row, width * 4) :
            inflate_rect(rfb, &rect, row, width * 4, false);
        if (rc < 0) return -1;
        if (!frame->pixels) continue;
        unsigned char *dst = frame->pixels + ((size_t)(y + j) * rfb->width + x) * 4;
        for (unsigned int i = 0; i < width * 4; i += 4) {
            frame->missing -= dst[i + 3] == 0;
            dst[i] = row[i + rfb->red];
            dst[i + 1] = row[i + rfb->green];
            dst[i + 2] = row[i + rfb->blue];
            dst[i + 3] = 255;
        }
    }
    if (encoding == SNAG_RFB_ZLIB) {
        /* Consume the flush marker, leaving the stream ready for the next rectangle. */
        return inflate_rect(rfb, &rect, row, 1, true);
    }
    return 0;
}

static int
read_update(struct snag_rfb *rfb, struct rfb_frame *frame, unsigned char *row)
{
    unsigned char header[7];
    for (;;) {
        if (rfb->read(rfb->opaque, header, 1) < 0) return -1;
        switch (header[0]) {
        case 0: {
            if (rfb->read(rfb->opaque, header, 3) < 0) return -1;
            unsigned int count = get16(header + 1);
            for (unsigned int i = 0; i < count; ++i) {
                if (read_rectangle(rfb, frame, row) < 0) return -1;
            }
            return count > 0;
        }
        case 1:
            if (rfb->read(rfb->opaque, header, 5) < 0 ||
                skip_bytes(rfb, get16(header + 3) * 6u) < 0) return -1;
            break;
        case 2:
            break;
        case 3:
            if (rfb->read(rfb->opaque, header, 7) < 0 ||
                skip_bytes(rfb, get32(header + 3)) < 0) return -1;
            break;
        default:
            return rfb_error(rfb, "Unsupported VNC server message");
        }
    }
}

static int
receive_frame(struct snag_rfb *rfb, struct rfb_frame *frame, bool screen)
{
    unsigned char *row = malloc((size_t)rfb->width * 4);
    if (!row) return rfb_error(rfb, "Cannot allocate VNC frame row");
    int rc = frame_request(rfb, screen ? rfb->width : 1, screen ? rfb->height : 1);
    if (!rc) {
        /* The response to a non-incremental request also confirms input delivery. */
        do {
            rc = read_update(rfb, frame, row);
        } while (rc >= 0 && (screen ? frame->missing != 0 : rc == 0));
    }
    if (frame->z_active) inflateEnd(&frame->z);
    free(row);
    return rc < 0 ? -1 : 0;
}

int
snag_rfb_confirm(struct snag_rfb *rfb)
{
    struct rfb_frame frame = {0};
    return receive_frame(rfb, &frame, false);
}

static int
thumbnail(struct snag_rfb *rfb, const unsigned char *pixels, unsigned char *scaled,
    unsigned int width, unsigned int height)
{
    for (unsigned int y = 0; y < height; ++y) {
        if (rfb->checkpoint(rfb->opaque) < 0) return -1;
        unsigned int top = y * rfb->height / height;
        unsigned int bottom = (y + 1) * rfb->height / height;
        for (unsigned int x = 0; x < width; ++x) {
            unsigned int left = x * rfb->width / width;
            unsigned int right = (x + 1) * rfb->width / width;
            unsigned int count = (right - left) * (bottom - top);
            uint32_t rgb[3] = {0};
            for (unsigned int j = top; j < bottom; ++j) {
                const unsigned char *p = pixels + ((size_t)j * rfb->width + left) * 4;
                for (unsigned int i = left; i < right; ++i, p += 4) {
                    rgb[0] += p[0];
                    rgb[1] += p[1];
                    rgb[2] += p[2];
                }
            }
            for (unsigned int c = 0; c < 3; ++c) *scaled++ = (unsigned char)(rgb[c] / count);
            *scaled++ = 255;
        }
    }
    return 0;
}

static int
encode_png(struct snag_rfb *rfb, const unsigned char *pixels, struct snag_buf *png)
{
    unsigned int width = rfb->width;
    unsigned int height = rfb->height;
    unsigned int largest = width > height ? width : height;
    unsigned char *scaled = NULL;
    if (largest > SNAG_RFB_THUMBNAIL) {
        width = (width * SNAG_RFB_THUMBNAIL + largest / 2) / largest;
        height = (height * SNAG_RFB_THUMBNAIL + largest / 2) / largest;
        if (!width) width = 1;
        if (!height) height = 1;
        scaled = malloc((size_t)width * height * 4);
        if (!scaled) return rfb_error(rfb, "Cannot allocate VNC thumbnail");
        if (thumbnail(rfb, pixels, scaled, width, height) < 0) {
            free(scaled);
            return -1;
        }
        pixels = scaled;
    }

    png_image image = {.version = PNG_IMAGE_VERSION, .format = PNG_FORMAT_RGBA,
        .width = width, .height = height};
    png_alloc_size_t size = 0;
    int rc = -1;
    if (png_image_write_to_memory(&image, NULL, &size, 0, pixels, 0, NULL) &&
        snag_buf_reserve(png, size) == 0 &&
        png_image_write_to_memory(&image, png->data, &size, 0, pixels, 0, NULL)) {
        png->len = size;
        rc = rfb->checkpoint(rfb->opaque);
    } else {
        rfb_error(rfb, "Cannot encode VNC frame as PNG");
    }
    png_image_free(&image);
    free(scaled);
    return rc;
}

int
snag_rfb_screen(struct snag_rfb *rfb, struct snag_buf *png)
{
    struct rfb_frame frame = {.missing = (size_t)rfb->width * rfb->height};
    frame.pixels = calloc(frame.missing, 4);
    if (!frame.pixels) return rfb_error(rfb, "Cannot allocate VNC frame");
    int rc = receive_frame(rfb, &frame, true);
    if (!rc) rc = encode_png(rfb, frame.pixels, png);
    free(frame.pixels);
    return rc;
}
