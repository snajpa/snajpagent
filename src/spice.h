/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_SPICE_H
#define SNAJPAGENT_SPICE_H

#include "app_internal.h"
#ifdef SNAJPAGENT_SPICE_LINKED
#include <spice-client.h>
#else
#include "process_host.h"
#endif
#ifndef _WIN32
#include <sys/un.h>
#endif

/* Primary display coordinates, with exclusive right and bottom edges. */
struct rect {
    int x, y, right, bottom;
};

struct snag_spice {
    struct snag_spice *next;
    char name[SNAG_CONFIG_PROVIDER_NAME_MAX + 1u];
#ifdef _WIN32
    char path[108];
#else
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    dev_t device;
    ino_t inode;
#endif
    struct app_state *owner;
    char *iso, *folder;
    bool writable, ready, lost, absolute, webdav, port;
    int slots, interrupted;
    int width, height;
    unsigned char *rgb;
    struct rect dirty;
    uint64_t last_frame;
#ifdef SNAJPAGENT_SPICE_LINKED
    SpiceSession *session;
    SpiceChannel *main, *display, *dav;
    SpiceUsbDeviceManager *usb;
    SpiceUsbDevice *cd;
    SpiceInputsChannel *inputs;
    bool painted;
#else
    struct snag_child worker;
    struct snag_buf pixels;
#endif
};

/* Primary display pixels are 32-bit BGRX. A view lasts until the next poll. */
struct spice_surface {
    int width, height, stride;
    const unsigned char *data;
};

int snag_spice_wait(struct snag_spice *, unsigned int);
const char *snag_spice_open(struct snag_spice *);
void snag_spice_release(struct snag_spice *);
void snag_spice_state(struct snag_spice *);
bool snag_spice_primary(struct snag_spice *, struct spice_surface *, bool);
void snag_spice_key(struct snag_spice *, unsigned int, unsigned int);
void snag_spice_pointer(struct snag_spice *, int, int, int);
bool snag_spice_flush(struct snag_spice *, uint64_t);
bool snag_spice_folder(struct snag_spice *, const char *, bool);
bool snag_spice_cd(struct snag_spice *, const char *);

#endif
