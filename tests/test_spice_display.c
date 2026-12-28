/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static void
put_rect(unsigned char *p, struct rect r)
{
    spice_put32(p, (uint32_t)r.y);
    spice_put32(p + 4, (uint32_t)r.x);
    spice_put32(p + 8, (uint32_t)r.bottom);
    spice_put32(p + 12, (uint32_t)r.right);
}

static void
primary(struct snag_spice *s, uint32_t id, unsigned int w, unsigned int h)
{
    unsigned char msg[20] = {0};
    spice_put32(msg, id);
    spice_put32(msg + 4, w);
    spice_put32(msg + 8, h);
    msg[12] = 32;
    msg[16] = 1;
    assert(spice_display_message(s, 314, msg, sizeof(msg)));
}

static size_t
base(unsigned char *msg, struct rect box, const struct rect *clips, uint32_t count)
{
    put_rect(msg + 4, box);
    if (!clips) return 21;
    msg[20] = 1;
    spice_put32(msg + 21, count);
    for (uint32_t i = 0; i < count; ++i) put_rect(msg + 25 + i * 16u, clips[i]);
    return 25 + count * 16u;
}

static unsigned char *
copy_image(unsigned char *msg, size_t start, struct rect src)
{
    spice_put32(msg + start, (uint32_t)(start + 36));
    put_rect(msg + start + 4, src);
    spice_put16(msg + start + 20, 8);
    return msg + start + 36;
}

static unsigned char *
bitmap(unsigned char *image, unsigned int w, unsigned int h, unsigned int stride,
    unsigned char format, bool top_down)
{
    spice_put32(image + 10, w);
    spice_put32(image + 14, h);
    image[18] = format;
    image[19] = top_down ? 4 : 0;
    spice_put32(image + 20, w);
    spice_put32(image + 24, h);
    spice_put32(image + 28, stride);
    return image + 36;
}

static void
damage(struct snag_spice *s, struct rect expected)
{
    struct rect r = s->dirty;
    assert(r.x == expected.x && r.y == expected.y && r.right == expected.right &&
        r.bottom == expected.bottom);
    /* The capture layer consumes damage after sampling. */
    s->dirty = (struct rect){0};
}

static uint32_t
pixel(struct spice_surface out, int x, int y)
{
    return spice_get32(out.data + (size_t)y * out.stride + (size_t)x * 4u) & 0x00ffffffu;
}

static void
raw_copy(void)
{
    struct snag_spice s = {0};
    struct spice_surface out;
    primary(&s, 0, 6, 5);
    assert(!snag_spice_primary(&s, &out, true));

    /* QEMU starts with a top-down BGRX DRAW_COPY, and then sends MARK. */
    unsigned char first[93 + 28 * 5] = {0};
    size_t start = base(first, (struct rect){0, 0, 6, 5}, NULL, 0);
    unsigned char *initial = bitmap(copy_image(first, start, (struct rect){0, 0, 6, 5}),
        6, 5, 28, 8, true);
    for (unsigned int y = 0; y < 5; ++y) {
        memset(initial + 28u * y, 0xee, 28);
        for (unsigned int x = 0; x < 6; ++x) {
            spice_put32(initial + 28u * y + x * 4u, 0xaaf00000u + y * 0x100u + x);
        }
    }
    assert(spice_display_message(&s, 304, first, sizeof(first)));
    assert(spice_display_message(&s, 102, NULL, 0));
    assert(snag_spice_primary(&s, &out, false));
    assert(out.width == 6 && out.height == 5 && out.stride == 24);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            assert(pixel(out, x, y) == 0xf00000u + (unsigned int)y * 0x100u + (unsigned int)x);
        }
    }
    damage(&s, (struct rect){0, 0, 6, 5});
    assert(!snag_spice_primary(&s, &out, false));
    assert(snag_spice_primary(&s, &out, true));

    /* The clipped destination retains its original source translation, even
     * when some of the destination lies off screen. This source is bottom-up,
     * BGR24 and has row padding. */
    const struct rect clips[] = {{-2, 1, 1, 4}, {1, 3, 7, 6}};
    unsigned char next[129 + 16 * 3] = {0};
    start = base(next, (struct rect){-1, 1, 2, 4}, clips, 2);
    unsigned char *update = bitmap(copy_image(next, start, (struct rect){1, 0, 4, 3}),
        4, 3, 16, 7, false);
    memset(update, 0xdb, 16 * 3);
    for (unsigned int y = 0; y < 3; ++y) {
        for (unsigned int x = 0; x < 4; ++x) {
            unsigned char *bgr = update + (2u - y) * 16u + x * 3u;
            bgr[0] = (unsigned char)(x + 1);
            bgr[1] = (unsigned char)(y + 3);
            bgr[2] = 12;
        }
    }
    assert(spice_display_message(&s, 304, next, sizeof(next)));
    assert(snag_spice_primary(&s, &out, false));
    assert(pixel(out, 0, 1) == 0x0c0303 && pixel(out, 0, 2) == 0x0c0403 &&
        pixel(out, 0, 3) == 0x0c0503 && pixel(out, 1, 3) == 0x0c0504);
    assert(pixel(out, 1, 1) == 0xf00101 && pixel(out, 2, 3) == 0xf00302 &&
        pixel(out, 1, 4) == 0xf00401);
    damage(&s, (struct rect){0, 1, 2, 4});

    for (size_t i = 0; i < sizeof(next); ++i) {
        assert(!spice_display_message(&s, 304, next, i));
    }
    spice_put32(next + 21, UINT32_MAX);
    assert(!spice_display_message(&s, 304, next, sizeof(next)));
    spice_put32(next + 21, 2);
    spice_put32(next + start, 21);
    assert(!spice_display_message(&s, 304, next, sizeof(next)));
    unsigned char *image = copy_image(next, start, (struct rect){1, 0, 4, 3});
    image[28] = 0;
    assert(!spice_display_message(&s, 304, next, sizeof(next)));
    image[28] = 16;
    next[start + 32] = 1;
    assert(!spice_display_message(&s, 304, next, sizeof(next)));
    next[start + 32] = 0;
    image[8] = 103;
    assert(!spice_display_message(&s, 304, next, sizeof(next)));
    assert(!spice_display_message(&s, 318, next, sizeof(next)));
    damage(&s, (struct rect){0});
    assert(snag_spice_primary(&s, &out, true) && pixel(out, 0, 1) == 0x0c0303);
    spice_display_free(&s);
}

static void
copy_bits(void)
{
    struct snag_spice s = {0};
    struct spice_surface out;
    primary(&s, 0, 6, 2);
    unsigned char msg[93 + 6 * 4] = {0};
    size_t start = base(msg, (struct rect){0, 0, 6, 1}, NULL, 0);
    unsigned char *data = bitmap(copy_image(msg, start, (struct rect){0, 0, 6, 1}),
        6, 1, 24, 8, true);
    for (unsigned int x = 0; x < 6; ++x) spice_put32(data + 4u * x, x + 1);
    assert(spice_display_message(&s, 304, msg, sizeof(msg)));
    damage(&s, (struct rect){0, 0, 6, 1});

    /* Rightward overlapping COPY_BITS with overlapping clip rectangles must
     * read from the previous image, including pixels overwritten by a clip. */
    const struct rect clips[] = {{1, 0, 4, 1}, {3, 0, 6, 1}};
    unsigned char move[25 + 32 + 8] = {0};
    base(move, (struct rect){1, 0, 6, 1}, clips, 2);
    assert(spice_display_message(&s, 104, move, sizeof(move)));
    assert(snag_spice_primary(&s, &out, false));
    assert(pixel(out, 0, 0) == 1);
    for (int x = 1; x < 6; ++x) assert(pixel(out, x, 0) == (unsigned int)x);
    damage(&s, (struct rect){1, 0, 6, 1});

    /* The first two pixels cannot be read from x=-2 and x=-1. */
    memset(move, 0, sizeof(move));
    start = base(move, (struct rect){0, 1, 6, 2}, NULL, 0);
    spice_put32(move + start, (uint32_t)-2);
    assert(spice_display_message(&s, 104, move, start + 8));
    for (int x = 0; x < 6; ++x) {
        assert(pixel(out, x, 1) == (x < 2 ? 0u : pixel(out, x - 2, 0)));
    }
    damage(&s, (struct rect){2, 1, 6, 2});
    spice_put32(move + start, (uint32_t)INT_MIN);
    assert(spice_display_message(&s, 104, move, start + 8));
    assert(!snag_spice_primary(&s, &out, false));
    spice_display_free(&s);
}

static void
surface_image(void)
{
    struct snag_spice s = {0};
    struct spice_surface out;
    primary(&s, 0, 3, 2);

    /* A 16-bit RGB555 pixel and a differently sized primary. */
    unsigned char draw[93 + 4] = {0};
    size_t start = base(draw, (struct rect){0, 0, 2, 1}, NULL, 0);
    unsigned char *p = bitmap(copy_image(draw, start, (struct rect){0, 0, 2, 1}),
        2, 1, 4, 6, true);
    spice_put16(p, 0x7d80);
    spice_put16(p + 2, 0x001f);
    assert(spice_display_message(&s, 304, draw, sizeof(draw)));
    assert(snag_spice_primary(&s, &out, false));
    assert(pixel(out, 0, 0) == 0xff6300 && pixel(out, 1, 0) == 0x0000ff);

    unsigned char move[57 + 18 + 4] = {0};
    start = base(move, (struct rect){1, 1, 3, 2}, NULL, 0);
    unsigned char *image = copy_image(move, start, (struct rect){0, 0, 2, 1});
    image[8] = 104;
    assert(spice_display_message(&s, 304, move, sizeof(move)));
    assert(pixel(out, 1, 1) == 0xff6300 && pixel(out, 2, 1) == 0x0000ff);
    damage(&s, (struct rect){0, 0, 3, 2});
    image[18] = 1;
    assert(!spice_display_message(&s, 304, move, sizeof(move)));
    assert(!snag_spice_primary(&s, &out, false));
    spice_display_free(&s);
}

static void
lifecycle(void)
{
    struct snag_spice s = {0};
    struct spice_surface out;
    primary(&s, 9, 3, 3);
    unsigned char draw[21 + 7 + 13] = {0};
    size_t start = base(draw, (struct rect){1, 1, 2, 3}, NULL, 0);
    spice_put32(draw, 9);
    draw[start] = 1;
    spice_put32(draw + start + 1, 0x563412u);
    spice_put16(draw + start + 5, 8);
    assert(spice_display_message(&s, 302, draw, sizeof(draw)));
    assert(snag_spice_primary(&s, &out, false) && pixel(out, 1, 2) == 0x563412);
    assert(pixel(out, 2, 2) == 0);
    damage(&s, (struct rect){1, 1, 2, 3});

    unsigned char clear[21 + 13] = {0};
    memcpy(clear, draw, 21);
    assert(spice_display_message(&s, 307, clear, sizeof(clear)));
    assert(pixel(out, 1, 1) == 0xffffff);
    assert(spice_display_message(&s, 306, clear, sizeof(clear)));
    assert(pixel(out, 1, 1) == 0);
    assert(spice_display_message(&s, 302, draw, sizeof(draw)));
    s.rgb = malloc(27);
    assert(s.rgb);
    assert(spice_display_message(&s, 103, NULL, 0));
    assert(!s.rgb && !snag_spice_primary(&s, &out, true));
    damage(&s, (struct rect){0});
    assert(spice_display_message(&s, 302, draw, sizeof(draw)));
    assert(snag_spice_primary(&s, &out, true));
    assert(!spice_display_message(&s, 315, (unsigned char[4]){8}, 4));
    assert(spice_display_message(&s, 315, (unsigned char[4]){9}, 4));
    assert(!snag_spice_primary(&s, &out, true));
    damage(&s, (struct rect){0});

    assert(!spice_display_message(&s, 314,
        (unsigned char[20]){[4] = 0xff, [5] = 0xff, [6] = 0xff, [7] = 0x7f,
            [8] = 4, [12] = 32, [16] = 1}, 20));
    assert(spice_display_message(&s, 101, (unsigned char[12]){2, 0, 0, 0, 2, 0, 0, 0, 32}, 12));
    spice_put32(clear, 0);
    assert(spice_display_message(&s, 307, clear, sizeof(clear)));
    assert(!snag_spice_primary(&s, &out, true));
    assert(spice_display_message(&s, 102, NULL, 0));
    assert(snag_spice_primary(&s, &out, false));
    assert(out.width == 2 && out.height == 2 && pixel(out, 1, 1) == 0xffffff);
    damage(&s, (struct rect){0, 0, 2, 2});
    assert(spice_display_message(&s, 103, NULL, 0));
    assert(!s.display && !snag_spice_primary(&s, &out, true));
    spice_display_free(&s);
}

int
main(void)
{
    raw_copy();
    copy_bits();
    surface_image();
    lifecycle();
    return 0;
}
