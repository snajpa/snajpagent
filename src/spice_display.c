/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice_wire.h"
#include "media.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Display-channel fields from spice-common/spice.proto. Keep this renderer
 * independent of the transport, pixman, the image caches and the video codecs. */
enum {
    DISPLAY_MODE = 101,
    DISPLAY_MARK = 102,
    DISPLAY_RESET = 103,
    DISPLAY_COPY_BITS = 104,
    DISPLAY_INVAL_LIST = 105,
    DISPLAY_INVAL_ALL_PIXMAPS = 106,
    DISPLAY_INVAL_PALETTE = 107,
    DISPLAY_INVAL_ALL_PALETTES = 108,
    DISPLAY_STREAM_DESTROY = 125,
    DISPLAY_STREAM_DESTROY_ALL = 126,
    DISPLAY_DRAW_FILL = 302,
    DISPLAY_DRAW_COPY = 304,
    DISPLAY_DRAW_BLACKNESS = 306,
    DISPLAY_DRAW_WHITENESS = 307,
    DISPLAY_SURFACE_CREATE = 314,
    DISPLAY_SURFACE_DESTROY = 315,
    DISPLAY_MONITORS_CONFIG = 317,
};

enum {
    CLIP_NONE = 0,
    CLIP_RECTS = 1,
    BRUSH_SOLID = 1,
    ROP_PUT = 8,
    SCALE_NEAREST = 1,
    SURFACE_PRIMARY = 1,
    SURFACE_XRGB = 32,
    SURFACE_ARGB = 96,
    SPICE_IMAGE_BITMAP = 0,
    IMAGE_SURFACE = 104,
    IMAGE_FLAGS = 1 | 2 | 4,
    BITMAP_RGB555 = 6,
    BITMAP_BGR24 = 7,
    BITMAP_BGRX = 8,
    BITMAP_BGRA = 9,
    BITMAP_TOP_DOWN = 4,
    RECT_SIZE = 16,
    IMAGE_DESCRIPTOR_SIZE = 18,
    BITMAP_HEADER_SIZE = 18,
    MASK_SIZE = 13,
};

/* The console exposes one primary, regardless of the advertised monitors. */
struct spice_display {
    uint32_t id;
    int width, height, stride;
    bool legacy, visible;
    unsigned char pixels[];
};

struct display_draw {
    struct rect box;
    struct rect area;
    const unsigned char *clips;
    size_t count;
};

struct display_source {
    const unsigned char *pixels;
    size_t stride;
    int width, height;
    int bpp;
    bool top_down;
    /* Source coordinates equal destination coordinates plus this translation. */
    int64_t dx, dy;
};

static bool
rect_empty(struct rect a)
{
    return a.x >= a.right || a.y >= a.bottom;
}

static struct rect
wire_rect(const unsigned char *p)
{
    return (struct rect){(int32_t)spice_get32(p + 4), (int32_t)spice_get32(p),
        (int32_t)spice_get32(p + 12), (int32_t)spice_get32(p + 8)};
}

static struct rect
rect_intersection(struct rect a, struct rect b)
{
    return (struct rect){a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y,
        a.right < b.right ? a.right : b.right, a.bottom < b.bottom ? a.bottom : b.bottom};
}

static void
rect_add(struct rect *total, struct rect r)
{
    if (rect_empty(*total)) {
        *total = r;
        return;
    }
    if (r.x < total->x) total->x = r.x;
    if (r.y < total->y) total->y = r.y;
    if (r.right > total->right) total->right = r.right;
    if (r.bottom > total->bottom) total->bottom = r.bottom;
}

static void
forget_frame(struct snag_spice *s)
{
    free(s->rgb);
    s->rgb = NULL;
    s->dirty = (struct rect){0};
}

void
spice_display_free(struct snag_spice *s)
{
    free(s->display);
    s->display = NULL;
    forget_frame(s);
}

static bool
create_primary(struct snag_spice *s, uint32_t id, uint32_t w, uint32_t h, bool legacy)
{
    if (s->display || !w || !h || w > INT_MAX / 4u || h > INT_MAX ||
        (size_t)h > SNAG_MEDIA_FILE_MAX / ((size_t)w * 4u)) {
        return false;
    }
    size_t bytes = (size_t)w * h * 4u;
    struct spice_display *d = calloc(1, sizeof(*d) + bytes);
    if (!d) return false;
    d->id = id;
    d->width = (int)w;
    d->height = (int)h;
    d->stride = (int)w * 4;
    d->legacy = legacy;
    s->display = d;
    forget_frame(s);
    return true;
}

bool
snag_spice_primary(struct snag_spice *s, struct spice_surface *out, bool full)
{
    struct spice_display *d = s->display;
    if (s->lost || !d || !d->visible || (!full && rect_empty(s->dirty))) return false;
    *out = (struct spice_surface){d->width, d->height, d->stride, d->pixels};
    return true;
}

static bool
parse_base(const struct spice_display *d, const unsigned char *p, size_t len,
    struct display_draw *draw, size_t *used)
{
    if (!d || len < 21 || spice_get32(p) != d->id) return false;
    draw->box = wire_rect(p + 4);
    if (draw->box.x > draw->box.right || draw->box.y > draw->box.bottom) return false;
    draw->area = rect_intersection(draw->box, (struct rect){0, 0, d->width, d->height});
    if (p[20] == CLIP_NONE) {
        draw->count = 1;
        *used = 21;
        return true;
    }
    if (p[20] != CLIP_RECTS || len < 25) return false;
    size_t count = spice_get32(p + 21);
    if (count > (len - 25) / RECT_SIZE) return false;
    draw->count = count;
    draw->clips = p + 25;
    *used = 25 + count * RECT_SIZE;
    return true;
}

static struct rect
clip_rect(const struct display_draw *draw, size_t i)
{
    if (!draw->clips) return draw->area;
    return rect_intersection(draw->area, wire_rect(draw->clips + i * RECT_SIZE));
}

static struct display_source
surface_source(const struct spice_display *d)
{
    return (struct display_source){.pixels = d->pixels, .stride = (size_t)d->stride,
        .width = d->width, .height = d->height, .bpp = 4, .top_down = true};
}

static bool
parse_source(const struct spice_display *d, const unsigned char *p, size_t len,
    struct display_source *src)
{
    if (len < IMAGE_DESCRIPTOR_SIZE || (p[9] & ~IMAGE_FLAGS)) return false;
    unsigned int type = p[8];
    if (type == IMAGE_SURFACE) {
        if (len < IMAGE_DESCRIPTOR_SIZE + 4 || spice_get32(p + IMAGE_DESCRIPTOR_SIZE) != d->id)
            return false;
        *src = surface_source(d);
        return true;
    }
    if (type != SPICE_IMAGE_BITMAP || len < IMAGE_DESCRIPTOR_SIZE + BITMAP_HEADER_SIZE)
        return false;
    uint32_t w = spice_get32(p + 10);
    uint32_t h = spice_get32(p + 14);
    const unsigned char *bitmap = p + IMAGE_DESCRIPTOR_SIZE;
    int bpp;
    switch (bitmap[0]) {
    case BITMAP_RGB555: bpp = 2; break;
    case BITMAP_BGR24: bpp = 3; break;
    case BITMAP_BGRX:
    case BITMAP_BGRA: bpp = 4; break;
    default: return false;
    }
    uint32_t stride = spice_get32(bitmap + 10);
    if (!w || !h || w > INT_MAX || h > INT_MAX || (bitmap[1] & ~BITMAP_TOP_DOWN) ||
        spice_get32(bitmap + 2) != w || spice_get32(bitmap + 6) != h ||
        spice_get32(bitmap + 14) || stride / (unsigned int)bpp < w ||
        h > (len - IMAGE_DESCRIPTOR_SIZE - BITMAP_HEADER_SIZE) / stride) {
        return false;
    }
    *src = (struct display_source){.pixels = bitmap + BITMAP_HEADER_SIZE, .stride = stride,
        .width = (int)w, .height = (int)h, .bpp = bpp, .top_down = bitmap[1] & BITMAP_TOP_DOWN};
    return true;
}

static const unsigned char *
source_row(const struct display_source *src, int x, int y)
{
    size_t row = (size_t)(y + src->dy);
    if (!src->top_down) row = (size_t)src->height - 1 - row;
    return src->pixels + row * src->stride + (size_t)(x + src->dx) * src->bpp;
}

static void
copy_row(unsigned char *dst, const unsigned char *p, int width, int bpp)
{
    if (bpp == 4) {
        memcpy(dst, p, (size_t)width * 4u);
        return;
    }
    for (int x = 0; x < width; ++x, dst += 4, p += bpp) {
        if (bpp == 3) {
            memcpy(dst, p, 3);
        } else {
            unsigned int v = spice_get16(p);
            for (unsigned int n = 0; n < 3; ++n, v >>= 5) {
                unsigned int channel = v & 31u;
                dst[n] = (unsigned char)((channel << 3) | (channel >> 2));
            }
        }
        dst[3] = 0;
    }
}

static bool
paint(struct snag_spice *s, const struct display_draw *draw, struct display_source src,
    uint32_t color)
{
    struct spice_display *d = s->display;
    unsigned char *snapshot = NULL;
    if (src.pixels == d->pixels) {
        if (!src.dx && !src.dy) return true;
        /* Rectangles may overlap or arrive in any order. For an in-place
         * copy, read all of them from the same pre-command image. */
        struct rect bounds = {0};
        for (size_t i = 0; i < draw->count; ++i) {
            struct rect r = clip_rect(draw, i);
            if (!rect_empty(r)) rect_add(&bounds, r);
        }
        if (rect_empty(bounds)) return true;
        size_t stride = (size_t)(bounds.right - bounds.x) * 4u;
        snapshot = malloc((size_t)(bounds.bottom - bounds.y) * stride);
        if (!snapshot) return false;
        for (int y = bounds.y; y < bounds.bottom; ++y) {
            memcpy(snapshot + (size_t)(y - bounds.y) * stride,
                source_row(&src, bounds.x, y), stride);
        }
        src = (struct display_source){.pixels = snapshot, .stride = stride, .bpp = 4,
            .top_down = true, .dx = -bounds.x, .dy = -bounds.y};
    }

    for (size_t i = 0; i < draw->count; ++i) {
        struct rect r = clip_rect(draw, i);
        if (rect_empty(r)) continue;
        for (int y = r.y; y < r.bottom; ++y) {
            unsigned char *dst = d->pixels + (size_t)y * d->stride + (size_t)r.x * 4u;
            if (src.pixels) {
                copy_row(dst, source_row(&src, r.x, y), r.right - r.x, src.bpp);
            } else {
                for (int x = r.x; x < r.right; ++x, dst += 4) spice_put32(dst, color);
            }
        }
        rect_add(&s->dirty, r);
        if (!d->legacy) d->visible = true;
    }
    free(snapshot);
    return true;
}

static int
clamp_edge(int64_t v, int bound)
{
    if (v <= 0) return 0;
    if (v >= bound) return bound;
    return (int)v;
}

static bool
draw_pixels(struct snag_spice *s, unsigned int type, const unsigned char *p, size_t len)
{
    struct display_draw draw = {0};
    struct spice_display *d = s->display;
    size_t used;
    if (!parse_base(d, p, len, &draw, &used)) return false;
    size_t tail = len - used;
    const unsigned char *op = p + used;
    struct display_source src = {0};
    uint32_t color = 0;
    switch (type) {
    case DISPLAY_COPY_BITS:
        if (tail != 8) return false;
        src = surface_source(d);
        src.dx = (int64_t)(int32_t)spice_get32(op) - draw.box.x;
        src.dy = (int64_t)(int32_t)spice_get32(op + 4) - draw.box.y;
        /* Also intersect the writable region with the translated source. */
        draw.area = rect_intersection(draw.area,
            (struct rect){clamp_edge(-src.dx, d->width), clamp_edge(-src.dy, d->height),
                clamp_edge(d->width - src.dx, d->width),
                clamp_edge(d->height - src.dy, d->height)});
        break;
    case DISPLAY_DRAW_COPY: {
        size_t fixed = 23 + MASK_SIZE;
        if (tail < fixed || spice_get16(op + 20) != ROP_PUT || op[22] > SCALE_NEAREST ||
            spice_get32(op + 32)) {
            return false;
        }
        /* Image pointers are offsets from the beginning of the message body. */
        size_t offset = spice_get32(op);
        if (offset < used + fixed || offset > len ||
            !parse_source(d, p + offset, len - offset, &src)) {
            return false;
        }
        struct rect r = wire_rect(op + 4);
        if (r.x < 0 || r.y < 0 || r.right > src.width || r.bottom > src.height ||
            rect_empty(r) || (int64_t)draw.box.right - draw.box.x != r.right - r.x ||
            (int64_t)draw.box.bottom - draw.box.y != r.bottom - r.y) {
            return false;
        }
        src.dx = (int64_t)r.x - draw.box.x;
        src.dy = (int64_t)r.y - draw.box.y;
        break;
    }
    case DISPLAY_DRAW_FILL:
        if (tail != 7 + MASK_SIZE || op[0] != BRUSH_SOLID ||
            spice_get16(op + 5) != ROP_PUT || spice_get32(op + 16)) {
            return false;
        }
        color = spice_get32(op + 1);
        break;
    case DISPLAY_DRAW_BLACKNESS:
    case DISPLAY_DRAW_WHITENESS:
        if (tail != MASK_SIZE || spice_get32(op + 9)) return false;
        if (type == DISPLAY_DRAW_WHITENESS) color = UINT32_MAX;
        break;
    default:
        return false;
    }
    return paint(s, &draw, src, color);
}

bool
spice_display_message(struct snag_spice *s, unsigned int type, const unsigned char *p, size_t len)
{
    struct spice_display *d = s->display;
    switch (type) {
    case DISPLAY_MODE:
        return len == 12 && spice_get32(p + 8) == 32 &&
            create_primary(s, 0, spice_get32(p), spice_get32(p + 4), true);
    case DISPLAY_SURFACE_CREATE: {
        if (len != 20 || spice_get32(p + 16) != SURFACE_PRIMARY) return false;
        uint32_t format = spice_get32(p + 12);
        return (format == SURFACE_XRGB || format == SURFACE_ARGB) &&
            create_primary(s, spice_get32(p), spice_get32(p + 4), spice_get32(p + 8), false);
    }
    case DISPLAY_SURFACE_DESTROY:
        if (len != 4 || !d || spice_get32(p) != d->id) return false;
        spice_display_free(s);
        return true;
    case DISPLAY_MARK:
        if (len || !d) return false;
        if (!d->visible) {
            d->visible = true;
            s->dirty = (struct rect){0, 0, d->width, d->height};
        }
        return true;
    case DISPLAY_RESET:
        if (len) return false;
        if (d && d->legacy) {
            spice_display_free(s);
        } else {
            forget_frame(s);
            if (d) {
                d->visible = false;
                memset(d->pixels, 0, (size_t)d->stride * d->height);
            }
        }
        return true;
    case DISPLAY_COPY_BITS:
    case DISPLAY_DRAW_FILL:
    case DISPLAY_DRAW_COPY:
    case DISPLAY_DRAW_BLACKNESS:
    case DISPLAY_DRAW_WHITENESS:
        return draw_pixels(s, type, p, len);
    /* These packets don't draw; the standalone renderer maintains no caches,
     * video streams, or per-monitor crops. */
    case DISPLAY_INVAL_LIST:
        return len >= 2 && len == 2 + (size_t)spice_get16(p) * 9u;
    case DISPLAY_INVAL_ALL_PIXMAPS:
        return len >= 1 && len == 1 + (size_t)p[0] * 10u;
    case DISPLAY_INVAL_PALETTE:
        return len == 8;
    case DISPLAY_STREAM_DESTROY:
        return len == 4;
    case DISPLAY_INVAL_ALL_PALETTES:
    case DISPLAY_STREAM_DESTROY_ALL:
        return len == 0;
    case DISPLAY_MONITORS_CONFIG:
        return len >= 4 && len == 4 + (size_t)spice_get16(p) * 28u;
    default:
        /* Unknown rendering must not leave a plausible but stale screen. */
        return false;
    }
}
