/* SPDX-License-Identifier: GPL-2.0-only */
#include "spice.h"
#include <limits.h>
#include <stdlib.h>

static void
invalidate(SpiceChannel *channel, int x, int y, int w, int h, struct snag_spice *s)
{
    (void)channel;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || w > INT_MAX - x || h > INT_MAX - y)
        return;
    s->painted = true;
    struct rect *d = &s->dirty;
    if (!d->right) {
        *d = (struct rect){x, y, x + w, y + h};
        return;
    }
    d->x = MIN(d->x, x);
    d->y = MIN(d->y, y);
    d->right = MAX(d->right, x + w);
    d->bottom = MAX(d->bottom, y + h);
}

static void
reset_primary(SpiceChannel *channel, struct snag_spice *s)
{
    (void)channel;
    free(s->rgb);
    s->rgb = NULL;
    s->painted = false;
    s->dirty = (struct rect){0};
}

static void
unshare(struct snag_spice *s)
{
    g_object_set(s->session, "share-dir-ro", TRUE, "shared-dir", NULL, NULL);
    g_clear_pointer(&s->folder, free);
    s->writable = false;
}

static void
channel_event(SpiceChannel *channel, SpiceChannelEvent event, struct snag_spice *s)
{
    if (event == SPICE_CHANNEL_OPENED) {
        if (SPICE_IS_INPUTS_CHANNEL(channel)) s->ready = true;
    } else if (channel == s->dav) {
        if (s->folder && event != SPICE_CHANNEL_NONE) unshare(s);
    } else if (event != SPICE_CHANNEL_NONE) {
        s->lost = true;
    }
}

static void
new_channel(SpiceSession *session, SpiceChannel *channel, struct snag_spice *s)
{
    int id;
    g_object_get(channel, "channel-id", &id, NULL);
    if (SPICE_IS_WEBDAV_CHANNEL(channel)) {
        /* Only a virtual root supports withdrawing the folder while keeping
         * the port open. Older backends need a real path to create a server. */
        if (s->dav) return;
        GObject *server = NULL;
        g_object_get(session, "webdav-server", &server, NULL);
        if (!server) return;
        g_object_unref(server);
        s->dav = channel;
        g_signal_connect(channel, "channel-event", G_CALLBACK(channel_event), s);
        return;
    }
    if (id != 0) return;
    if (SPICE_IS_MAIN_CHANNEL(channel)) {
        s->main = channel;
    } else if (SPICE_IS_INPUTS_CHANNEL(channel)) {
        s->inputs = SPICE_INPUTS_CHANNEL(channel);
    } else if (SPICE_IS_DISPLAY_CHANNEL(channel)) {
        s->display = channel;
        g_signal_connect(channel, "display-invalidate", G_CALLBACK(invalidate), s);
        g_signal_connect(channel, "display-primary-destroy", G_CALLBACK(reset_primary), s);
    } else {
        return;
    }
    g_signal_connect(channel, "channel-event", G_CALLBACK(channel_event), s);
    if (channel != s->main && !spice_channel_connect(channel)) s->lost = true;
}

static void
remove_channel(SpiceSession *session, SpiceChannel *channel, struct snag_spice *s)
{
    (void)session;
    g_signal_handlers_disconnect_by_data(channel, s);
    if (channel == s->dav) {
        s->dav = NULL;
        if (s->folder) unshare(s);
    }
    if (channel == s->main || channel == s->display || (void *)channel == s->inputs)
        s->lost = true;
}

void
snag_spice_poll(void)
{
    /* A busy guest must still let the owner service its terminal and steering. */
    uint64_t start = snag_monotonic_ms();
    while (g_main_context_iteration(NULL, FALSE)) {
        if (snag_monotonic_ms() - start >= 5u) break;
    }
}

void
snag_spice_release(struct snag_spice *s)
{
    GList *channels = spice_session_get_channels(s->session);
    for (GList *p = channels; p; p = p->next)
        g_signal_handlers_disconnect_by_data(p->data, s);
    g_list_free(channels);
    g_signal_handlers_disconnect_by_data(s->session, s);
    if (s->usb) g_signal_handlers_disconnect_by_data(s->usb, s);
    if (s->folder) unshare(s);
    spice_session_disconnect(s->session);
    g_object_unref(s->session);
    /* spice_session_disconnect queues channel destruction as a GLib idle. */
    snag_spice_poll();
    g_main_context_release(g_main_context_default());
}

/* Only the emulated CD belongs to this client. Never select a host USB device.
 * The manager owns the device from device-added through device-removed. */
static void
usb_added(SpiceUsbDeviceManager *usb, SpiceUsbDevice *device, struct snag_spice *s)
{
    if (spice_usb_device_manager_is_device_shared_cd(usb, device)) s->cd = device;
}

static void
usb_removed(SpiceUsbDeviceManager *usb, SpiceUsbDevice *device, struct snag_spice *s)
{
    (void)usb;
    if (s->cd != device) return;
    s->cd = NULL;
    g_clear_pointer(&s->iso, free);
}

void
snag_spice_state(struct snag_spice *s)
{
    int mode = 0;
    gboolean opened = FALSE;
    if (s->main) g_object_get(s->main, "mouse-mode", &mode, NULL);
    s->absolute = mode == SPICE_MOUSE_MODE_CLIENT;
    s->webdav = s->dav != NULL;
    if (s->dav) g_object_get(s->dav, "port-opened", &opened, NULL);
    s->port = opened;
    if (s->usb) g_object_get(s->usb, "free-channels", &s->slots, NULL);
}

const char *
snag_spice_open(struct snag_spice *s)
{
    /* All sessions dispatch on the same thread. GLib allows nested acquisitions;
     * each client releases its own acquisition when it closes. */
    if (!g_main_context_acquire(g_main_context_default()))
        return "SPICE is busy in another owner. Disconnect that console first.";
    s->session = spice_session_new();
    g_object_set(s->session, "unix-path", s->path, "proxy", "", "enable-audio", FALSE,
        "shared-dir", NULL, "share-dir-ro", TRUE, "enable-smartcard", FALSE,
        "gl-scanout", FALSE, "enable-usbredir", TRUE, NULL);
    s->usb = spice_usb_device_manager_get(s->session, NULL);
    if (s->usb) {
        g_object_set(s->usb, "auto-connect", FALSE, NULL);
        g_signal_connect(s->usb, "device-added", G_CALLBACK(usb_added), s);
        g_signal_connect(s->usb, "device-removed", G_CALLBACK(usb_removed), s);
    }
    g_signal_connect(s->session, "channel-new", G_CALLBACK(new_channel), s);
    g_signal_connect(s->session, "channel-destroy", G_CALLBACK(remove_channel), s);
    if (!spice_session_connect(s->session)) s->lost = true;
    return NULL;
}

bool
snag_spice_primary(struct snag_spice *s, struct spice_surface *out, bool full)
{
    SpiceDisplayPrimary p;
    if (!full && !s->dirty.right) return false;
    if (!s->display || !s->painted || !spice_display_channel_get_primary(s->display, 0, &p) ||
        !p.data) return false;
    int stride = p.format == SPICE_SURFACE_FMT_32_xRGB || p.format == SPICE_SURFACE_FMT_32_ARGB
        ? p.stride : 0;
    *out = (struct spice_surface){p.width, p.height, stride, p.data};
    snag_spice_state(s);
    return true;
}

static const unsigned int modifiers[] = {29, 42, 56, 0x15b};

void
snag_spice_key(struct snag_spice *s, unsigned int code, unsigned int mask)
{
    SpiceInputsChannel *inputs = s->inputs;
    for (size_t i = 0; i < G_N_ELEMENTS(modifiers); ++i) {
        if (mask & (1u << i)) spice_inputs_channel_key_press(inputs, modifiers[i]);
    }
    spice_inputs_channel_key_press_and_release(inputs, code);
    for (size_t i = G_N_ELEMENTS(modifiers); i > 0; --i) {
        if (mask & (1u << (i - 1))) spice_inputs_channel_key_release(inputs, modifiers[i - 1]);
    }
}

static void
flushed(GObject *source, GAsyncResult *result, void *data)
{
    (void)data;
    gboolean ok = spice_channel_flush_finish(SPICE_CHANNEL(source), result, NULL);
    g_object_set_data(source, "snag-flushed", GINT_TO_POINTER(ok ? 1 : -1));
}

void
snag_spice_pointer(struct snag_spice *s, int x, int y, int button)
{
    spice_inputs_channel_position(s->inputs, x, y, 0, 0);
    if (button) {
        spice_inputs_channel_button_press(s->inputs, button, 0);
        spice_inputs_channel_button_release(s->inputs, button, 0);
    }
}

bool
snag_spice_flush(struct snag_spice *s, uint64_t start)
{
    g_object_set_data(G_OBJECT(s->inputs), "snag-flushed", NULL);
    spice_channel_flush_async(SPICE_CHANNEL(s->inputs), NULL, flushed, NULL);
    while (!s->lost) {
        snag_spice_poll();
        if (s->lost) break;
        int state = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(s->inputs), "snag-flushed"));
        if (state > 0) return true;
        if (state < 0 || snag_monotonic_ms() - start >= s->owner->session.max_wait_ms) break;
        if (snag_spice_wait(s, 5u)) break;
    }
    return false;
}

bool
snag_spice_folder(struct snag_spice *s, const char *path, bool writable)
{
    if (!path) {
        unshare(s);
        return true;
    }
    g_object_set(s->session, "shared-dir", path, "share-dir-ro", !writable, NULL);
    if (spice_channel_connect(s->dav)) return true;
    unshare(s);
    return false;
}

/* The manager outlives the async callback even if the owner cancels a call.
 * A cancelled or failed operation releases this client and its device. */
static void
cd_finished(GObject *source, GAsyncResult *res, void *data)
{
    SpiceUsbDeviceManager *usb = SPICE_USB_DEVICE_MANAGER(source);
    bool ok = data ? spice_usb_device_manager_connect_device_finish(usb, res, NULL) :
                     spice_usb_device_manager_disconnect_device_finish(usb, res, NULL);
    g_object_set_data(source, "snag-cd", GINT_TO_POINTER(ok ? 1 : -1));
}

bool
snag_spice_cd(struct snag_spice *s, const char *path)
{
    SpiceUsbDeviceManager *usb = s->usb;
    g_object_set_data(G_OBJECT(usb), "snag-cd", NULL);
    if (path) {
        if (!spice_usb_device_manager_create_shared_cd_device(usb, s->iso, NULL)) {
            return false;
        }
    } else {
        if (!spice_usb_device_manager_is_device_connected(usb, s->cd))
            return false;
        spice_usb_device_manager_disconnect_device_async(usb, s->cd, NULL, cd_finished, NULL);
    }
    uint64_t start = snag_monotonic_ms();
    bool created = false;
    for (;;) {
        snag_spice_poll();
        if (s->lost) break;
        if (path && !created && s->cd) {
            if (!spice_usb_device_manager_can_redirect_device(usb, s->cd, NULL)) break;
            spice_usb_device_manager_connect_device_async(usb, s->cd, NULL, cd_finished,
                GINT_TO_POINTER(1));
            created = true;
        }
        int state = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(usb), "snag-cd"));
        if (state > 0) {
            if (path && s->cd) return true;
            if (!path && !s->cd) return true;
        }
        if (state < 0 || snag_monotonic_ms() - start >= s->owner->session.max_wait_ms) break;
        if (snag_spice_wait(s, 5u)) break;
    }
    return false;
}
