/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_SPICE_WIRE_H
#define SNAJPAGENT_SPICE_WIRE_H

#include "spice.h"

/* The protocol is little-endian. Fields in SPICE messages are not aligned. */
static inline uint16_t
spice_get16(const void *src)
{
    const unsigned char *p = src;
    return (uint16_t)(p[0] | p[1] << 8);
}

static inline uint32_t
spice_get32(const void *src)
{
    const unsigned char *p = src;
    return spice_get16(p) | (uint32_t)spice_get16(p + 2) << 16;
}

static inline uint64_t
spice_get64(const void *src)
{
    const unsigned char *p = src;
    return spice_get32(p) | (uint64_t)spice_get32(p + 4) << 32;
}

static inline void
spice_put16(void *dst, uint16_t value)
{
    unsigned char *p = dst;
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
}

static inline void
spice_put32(void *dst, uint32_t value)
{
    unsigned char *p = dst;
    spice_put16(p, (uint16_t)value);
    spice_put16(p + 2, (uint16_t)(value >> 16));
}

static inline void
spice_put64(void *dst, uint64_t value)
{
    unsigned char *p = dst;
    spice_put32(p, (uint32_t)value);
    spice_put32(p + 4, (uint32_t)(value >> 32));
}

bool spice_display_message(struct snag_spice *, unsigned int, const unsigned char *, size_t);
void spice_display_free(struct snag_spice *);

bool spice_usb_start(struct snag_spice *);
bool spice_usb_data(struct snag_spice *, const unsigned char *, size_t);
bool spice_usb_send(struct snag_spice *, const void *, size_t);
void spice_usb_free(struct snag_spice *);

bool spice_dav_available(void);
bool spice_dav_data(struct snag_spice *, const unsigned char *, size_t);
bool spice_dav_send(struct snag_spice *, const void *, size_t);
bool spice_dav_poll(struct snag_spice *);
void spice_dav_free(struct snag_spice *);

#endif
