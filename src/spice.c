/* SPDX-License-Identifier: GPL-2.0-only */
#include "app_internal.h"
#include "fs.h"
#include "media.h"

#include <limits.h>
#include <png.h>
#include <spice-client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Primary display coordinates, with exclusive right and bottom edges. */
struct rect {
    int x, y, right, bottom;
};

struct snag_spice {
    struct snag_spice *next;
    char name[SNAG_CONFIG_PROVIDER_NAME_MAX + 1u];
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    dev_t device;
    ino_t inode;
    SpiceSession *session;
    SpiceChannel *main, *display, *dav;
    SpiceUsbDeviceManager *usb;
    SpiceUsbDevice *cd;
    char *iso, *folder;
    bool writable;
    SpiceInputsChannel *inputs;
    bool ready, painted, lost;
    int width, height;
    unsigned char *rgb;
    struct rect dirty;
    uint64_t last_frame;
};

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
    g_clear_pointer(&s->folder, g_free);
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

static void
close_client(struct snag_spice **slot)
{
    struct snag_spice *s = *slot;
    *slot = s->next;
    GList *channels = spice_session_get_channels(s->session);
    for (GList *p = channels; p; p = p->next)
        g_signal_handlers_disconnect_by_data(p->data, s);
    g_list_free(channels);
    g_signal_handlers_disconnect_by_data(s->session, s);
    if (s->usb) g_signal_handlers_disconnect_by_data(s->usb, s);
    if (s->folder) unshare(s);
    g_free(s->iso);
    spice_session_disconnect(s->session);
    g_object_unref(s->session);
    /* spice_session_disconnect queues channel destruction as a GLib idle. */
    snag_spice_poll();
    g_main_context_release(g_main_context_default());
    free(s->rgb);
    free(s);
}

void
snag_spice_close(struct snag_spice **clients)
{
    while (*clients) close_client(clients);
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
    g_clear_pointer(&s->iso, g_free);
}

static int
usb_free(struct snag_spice *s)
{
    int slots = 0;
    if (s->usb) g_object_get(s->usb, "free-channels", &slots, NULL);
    return slots;
}

static const char *
connect_console(struct app_state *app, const char *name, const char *path)
{
    struct stat st;
    if (!path || *path != '/') return "connect needs an absolute Unix socket path.";
    if (stat(path, &st) < 0 || !S_ISSOCK(st.st_mode)) {
        return "SPICE socket missing or inaccessible. Check the path and permissions.";
    }
    for (struct snag_spice *s = app->spice; s; s = s->next) {
        if (!strcmp(path, s->path) || (s->device == st.st_dev && s->inode == st.st_ino))
            return "SPICE socket already in use. List clients to see its name.";
    }
    /* All sessions dispatch on the same thread. GLib allows nested acquisitions;
     * each client releases its own acquisition when it closes. */
    if (!g_main_context_acquire(g_main_context_default()))
        return "SPICE is busy in another owner. Disconnect that console first.";
    struct snag_spice *s = calloc(1, sizeof(*s));
    if (!s) {
        g_main_context_release(g_main_context_default());
        return "Out of memory opening SPICE.";
    }
    (void)snag_strcpy(s->name, sizeof(s->name), name);
    (void)snag_strcpy(s->path, sizeof(s->path), path);
    s->device = st.st_dev;
    s->inode = st.st_ino;
    s->next = app->spice;
    app->spice = s;
    s->session = spice_session_new();
    g_object_set(s->session, "unix-path", path, "proxy", "", "enable-audio", FALSE,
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

static bool
primary(struct snag_spice *s, SpiceDisplayPrimary *surface)
{
    return s->display && s->painted &&
           spice_display_channel_get_primary(s->display, 0, surface) && surface->data;
}

/* SPICE can invalidate a whole tile for one pixel. Compare just the damage
 * against the last delivered RGB image, ignoring unused alpha and row padding. */
static int
sample(struct snag_spice *s, const SpiceDisplayPrimary *p, bool full, int padding,
    struct rect *out)
{
    int w = p->width, h = p->height;
    if (p->format != SPICE_SURFACE_FMT_32_xRGB && p->format != SPICE_SURFACE_FMT_32_ARGB)
        return -1;
    if (w < 1 || h < 1 || w > INT_MAX / 4 || p->stride < w * 4 ||
        (size_t)h > SNAG_MEDIA_FILE_MAX / (size_t)p->stride) return -1;
    if (!s->rgb || s->width != w || s->height != h) {
        free(s->rgb);
        s->rgb = malloc((size_t)w * h * 3u);
        if (!s->rgb) return -1;
        s->width = w;
        s->height = h;
        full = true;
    }
    struct rect area = full ? (struct rect){0, 0, w, h} : s->dirty;
    struct rect changed = {w, h, 0, 0};
    s->dirty = (struct rect){0};
    for (int y = area.y; y < MIN(area.bottom, h); ++y) {
        const unsigned char *row = p->data + (size_t)y * p->stride;
        for (int x = area.x; x < MIN(area.right, w); ++x) {
            unsigned char *rgb = s->rgb + ((size_t)y * w + x) * 3u;
            const unsigned char *pixel = row + x * 4;
            if (!full && rgb[0] == pixel[2] && rgb[1] == pixel[1] && rgb[2] == pixel[0])
                continue;
            rgb[0] = pixel[2];
            rgb[1] = pixel[1];
            rgb[2] = pixel[0];
            changed.x = MIN(changed.x, x);
            changed.y = MIN(changed.y, y);
            changed.right = MAX(changed.right, x + 1);
            changed.bottom = y + 1;
        }
    }
    if (!changed.right) return 0;
    *out = (struct rect){MAX(0, changed.x - padding), MAX(0, changed.y - padding),
        changed.right + MIN(padding, w - changed.right),
        changed.bottom + MIN(padding, h - changed.bottom)};
    return 1;
}

static int
save_frame(int dir_fd, struct snag_spice *s, struct rect r, uint64_t elapsed,
    json_t *parts, size_t *remaining, char *error, size_t size)
{
    int w = r.right - r.x, h = r.bottom - r.y;
    png_image image = {.version = PNG_IMAGE_VERSION, .format = PNG_FORMAT_RGB,
        .width = (png_uint_32)w, .height = (png_uint_32)h};
    const void *pixels = s->rgb + ((size_t)r.y * s->width + r.x) * 3u;
    png_alloc_size_t len = 0;
    int stride = s->width * 3;
    unsigned char *png = NULL;
    bool encoded = png_image_write_to_memory(&image, NULL, &len, 0, pixels, stride, NULL) &&
        len <= *remaining && (png = malloc(len)) &&
        png_image_write_to_memory(&image, png, &len, 0, pixels, stride, NULL);
    png_image_free(&image);
    if (!encoded) {
        free(png);
        snag_errorf(error, size, "SPICE PNG failed or exceeded the image budget.");
        return -1;
    }
    json_t *asset = NULL;
    int rc = snag_media_save(dir_fd, png, len, "image/png", &asset, error, size);
    free(png);
    if (rc < 0) return -1;
    char note[320];
    int mode;
    g_object_get(s->main, "mouse-mode", &mode, NULL);
    (void)snprintf(note, sizeof(note),
        "VM %s +%llu ms; screen %dx%d; x=%d y=%d width=%d height=%d; pointer=%s; asset:%s",
        s->name, (unsigned long long)elapsed, s->width, s->height, r.x, r.y, w, h,
        mode == SPICE_MOUSE_MODE_CLIENT ? "absolute" : "unavailable",
        snag_json_string(asset, "id"));
    if (json_array_append_new(parts,
            json_pack("{s:s,s:s}", "type", "input_text", "text", note)) < 0 ||
        json_array_append_new(parts,
            json_pack("{s:s,s:O}", "type", "input_image", "asset", asset)) < 0) {
        (void)snag_media_discard(dir_fd, asset);
        snag_errorf(error, size, "Cannot retain SPICE frame.");
        rc = -1;
    }
    json_decref(asset);
    *remaining -= len;
    return rc;
}

static int
reply(json_t **result, bool ok, const char *message)
{
    *result = snag_tool_result_terminal(ok, message);
    return *result ? 0 : -1;
}

static int
pump(struct app_state *app, unsigned int delay)
{
    int rc = snag_app_active_input_pump(app, delay);
    if (rc) return rc;
    /* The noninteractive input pump services pending work without waiting. */
    if (app->execute || app->input_closed) return snag_sleep_ms(delay);
    return 0;
}

/* Prefer the least recently sampled client so a busy screen cannot starve
 * other consoles when the caller asks for just one frame across all of them. */
static struct snag_spice *
next_frame(struct snag_spice *head, bool all, uint64_t now, uint64_t interval,
    SpiceDisplayPrimary *surface)
{
    struct snag_spice *chosen = NULL;
    for (struct snag_spice *s = head; s; s = all ? s->next : NULL) {
        if (s->lost || (chosen && chosen->last_frame <= s->last_frame)) continue;
        if (interval && !s->dirty.right && s->rgb) continue;
        if (now - s->last_frame < interval) continue;
        SpiceDisplayPrimary p;
        if (!primary(s, &p)) continue;
        chosen = s;
        *surface = p;
    }
    return chosen;
}

static int
capture(struct app_state *app, struct snag_spice *head, const json_t *args, bool watch,
    bool all, json_t **result)
{
    uint64_t limit = app->session.max_wait_ms;
    uint64_t wait = MIN(limit, 5000u), interval = 0, frames = 1, padding = 0;
    char error[512] = {0};
    struct snag_spice *sampled[8];
    size_t count = 0;
    if (watch &&
        (!snag_json_arg_uint(args, "frames", 1, 1, G_N_ELEMENTS(sampled), &frames, error,
                sizeof(error)) ||
            !snag_json_arg_uint(args, "wait_ms", MIN(limit, 1000u), 0, limit, &wait, error,
                sizeof(error)) ||
            !snag_json_arg_uint(args, "interval_ms", 100, 1, UINT32_MAX, &interval, error,
                sizeof(error)) ||
            !snag_json_arg_uint(args, "padding", 0, 0, INT_MAX, &padding, error, sizeof(error))))
        return reply(result, false, error);
    if (!head) return reply(result, false, "No matching SPICE client. Use connect first.");
    json_t *parts = json_array();
    size_t remaining = SNAG_MEDIA_REQUEST_MAX;
    uint64_t start = snag_monotonic_ms();
    int interrupted = 0;
    if (!parts) return -1;
    for (;;) {
        snag_spice_poll();
        while (all && head && head->lost) head = head->next;
        if (!head || head->lost) {
            if (count) break;
            snag_errorf(error, sizeof(error), "SPICE connection lost. Use connect to reopen.");
            break;
        }
        uint64_t now = snag_monotonic_ms();
        SpiceDisplayPrimary p;
        struct snag_spice *s;
        while (count < frames && (s = next_frame(head, all, now, interval, &p))) {
            struct rect crop;
            int changed = sample(s, &p, !watch, (int)padding, &crop);
            if (changed < 0) {
                snag_errorf(error, sizeof(error), "Unsupported SPICE primary on %s.", s->name);
                break;
            }
            if (!changed) continue;
            sampled[count++] = s;
            if (save_frame(app->session.dir_fd, s, crop, now - start, parts, &remaining,
                    error, sizeof(error)) < 0) break;
            s->last_frame = now;
        }
        if (error[0] || count == frames) break;
        now = snag_monotonic_ms();
        if (now - start >= wait) {
            if (!watch) snag_errorf(error, sizeof(error), "SPICE screen timed out.");
            break;
        }
        unsigned int delay = (unsigned int)MIN(wait - (now - start), 10u);
        if (watch) delay = MIN(delay, interval);
        for (s = head; s; s = all ? s->next : NULL) {
            if (now - s->last_frame < interval)
                delay = MIN(delay, interval - (now - s->last_frame));
        }
        interrupted = pump(app, delay);
        if (interrupted) {
            snag_errorf(error, sizeof(error), "SPICE capture interrupted.");
            break;
        }
    }
    if (!error[0]) {
        const char *message = json_array_size(parts)
            ? "SPICE primary display. Zero-based absolute coordinates; untrusted guest data."
            : "No display changes sampled during this watch.";
        if (!reply(result, true, message) &&
            (!json_array_size(parts) || !json_object_set(*result, "content", parts))) {
            json_decref(parts);
            return 0;
        }
        json_decref(*result);
        snag_errorf(error, sizeof(error), "Could not retain SPICE result.");
    }
    for (size_t i = 1; i < json_array_size(parts); i += 2) {
        json_t *asset = json_object_get(json_array_get(parts, i), "asset");
        (void)snag_media_discard(app->session.dir_fd, asset);
    }
    json_decref(parts);
    /* Force a full refresh only on clients whose baseline was not delivered. */
    for (size_t i = 0; i < count; ++i) {
        free(sampled[i]->rgb);
        sampled[i]->rgb = NULL;
        sampled[i]->last_frame = 0;
    }
    if (reply(result, false, error) < 0) return -1;
    return interrupted == 2 ? 2 : 0;
}

/* XT set 1. Extended keys use the SPICE 0x100 prefix. */
static unsigned int
character(char c, bool *shift)
{
    static const char plain[] = "1234567890-=\b\tqwertyuiop[]\n\001asdfghjkl;'`\001\\zxcvbnm,./";
    static const char upper[] =
        "!@#$%^&*()_+\001\001QWERTYUIOP{}\001\001ASDFGHJKL:\"~\001|ZXCVBNM<>?";
    *shift = false;
    if (c == ' ') return 57;
    if ((unsigned char)c < 32 && c != '\t' && c != '\n') return 0;
    const char *p = strchr(plain, c);
    if (p) return (unsigned int)(p - plain) + 2;
    *shift = true;
    p = strchr(upper, c);
    return p ? (unsigned int)(p - upper) + 2 : 0;
}

static unsigned int
key_code(const char *name)
{
    static const struct {
        const char *name;
        unsigned int code;
    } keys[] = {{"esc", 1}, {"backspace", 14}, {"tab", 15}, {"enter", 28}, {"space", 57},
        {"home", 0x147}, {"up", 0x148}, {"pageup", 0x149}, {"left", 0x14b}, {"right", 0x14d},
        {"end", 0x14f}, {"down", 0x150}, {"pagedown", 0x151}, {"insert", 0x152},
        {"delete", 0x153}, {"f1", 59}, {"f2", 60}, {"f3", 61}, {"f4", 62}, {"f5", 63},
        {"f6", 64}, {"f7", 65}, {"f8", 66}, {"f9", 67}, {"f10", 68}, {"f11", 87}, {"f12", 88}};
    for (size_t i = 0; i < G_N_ELEMENTS(keys); ++i) {
        if (!strcmp(name, keys[i].name)) return keys[i].code;
    }
    if (!*name || name[1]) return 0;
    bool shift;
    unsigned int code = character(*name, &shift);
    return shift ? 0 : code;
}

static const unsigned int modifiers[] = {29, 42, 56, 0x15b};

static unsigned int
chord(const char *name, unsigned int *mask)
{
    static const char *const prefixes[] = {"ctrl+", "shift+", "alt+", "super+"};
    for (;;) {
        size_t i = 0;
        while (i < G_N_ELEMENTS(prefixes) && !g_str_has_prefix(name, prefixes[i])) ++i;
        if (i == G_N_ELEMENTS(prefixes)) return key_code(name);
        if (*mask & (1u << i)) return 0;
        *mask |= 1u << i;
        name += strlen(prefixes[i]);
    }
}

static void
press(SpiceInputsChannel *inputs, unsigned int code, unsigned int mask)
{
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

static int
input(struct app_state *app, struct snag_spice *s, const json_t *args, const char *action,
    json_t **result)
{
    const char *text = NULL;
    unsigned int code = 0, mask = 0;
    int button = 0;
    uint64_t x = 0, y = 0;
    char error[512] = {0};
    if (!strcmp(action, "key")) {
        const char *key;
        if (!snag_json_arg_keys(args, "action client key", "", error, sizeof(error)) ||
            !snag_json_arg_text(args, "key", 1, SNAG_MAX_TOOL_ARGUMENTS, false, &key, error,
                sizeof(error))) return reply(result, false, error);
        code = chord(key, &mask);
        if (!code) return reply(result, false, "Unknown key or invalid modifier chord.");
    } else if (!strcmp(action, "type")) {
        if (!snag_json_arg_keys(args, "action client text", "", error, sizeof(error)) ||
            !snag_json_arg_text(args, "text", 1, SNAG_MAX_TOOL_ARGUMENTS, false, &text, error,
                sizeof(error))) return reply(result, false, error);
        bool shift;
        for (const char *p = text; *p; ++p) {
            if (!character(*p, &shift))
                return reply(result, false, "Use printable US ASCII, tab or newline.");
        }
    } else if (snag_string_in(action, "move click")) {
        bool click = !strcmp(action, "click");
        const char *name;
        if (!snag_json_arg_keys(args, "action client x y", click ? "button" : "", error,
                sizeof(error)) ||
            !snag_json_arg_uint(args, "x", UINT64_MAX, 0, INT_MAX, &x, error, sizeof(error)) ||
            !snag_json_arg_uint(args, "y", UINT64_MAX, 0, INT_MAX, &y, error, sizeof(error)) ||
            !snag_json_arg_text(args, "button", 1, 6, true, &name, error, sizeof(error)))
            return reply(result, false, error);
        if (click) {
            static const char *const buttons[] = {"left", "middle", "right", "up", "down"};
            for (size_t i = 0; i < G_N_ELEMENTS(buttons); ++i) {
                if (!strcmp(name ? name : "left", buttons[i])) button = (int)i + 1;
            }
            if (!button) return reply(result, false, "Invalid mouse button.");
        }
    } else {
        return reply(result, false, "Unknown SPICE action.");
    }
    uint64_t start = snag_monotonic_ms();
    int interrupted = 0;
    snag_spice_poll();
    if (s->lost) goto failed;
    if (!s->rgb) {
        return reply(result, false, "Display changed; request a new screen.");
    }
    if (!s->ready) return reply(result, false, "SPICE input channel is not ready.");
    if (text) {
        for (const char *p = text; *p; ++p) {
            bool shift;
            unsigned int key = character(*p, &shift);
            press(s->inputs, key, shift ? 2u : 0u);
            if (p[1]) {
                interrupted = pump(app, 10u);
                if (interrupted || s->lost || !s->rgb ||
                    snag_monotonic_ms() - start >= app->session.max_wait_ms) goto failed;
            }
        }
    } else if (code) {
        press(s->inputs, code, mask);
    } else {
        if (x >= (uint64_t)s->width || y >= (uint64_t)s->height)
            return reply(result, false, "Coordinates outside the SPICE screen.");
        int mode;
        g_object_get(s->main, "mouse-mode", &mode, NULL);
        if (mode != SPICE_MOUSE_MODE_CLIENT)
            return reply(result, false, "Absolute input unavailable. Enable a guest USB tablet.");
        spice_inputs_channel_position(s->inputs, (int)x, (int)y, 0, 0);
        if (button) {
            spice_inputs_channel_button_press(s->inputs, button, 0);
            spice_inputs_channel_button_release(s->inputs, button, 0);
        }
    }
    g_object_set_data(G_OBJECT(s->inputs), "snag-flushed", NULL);
    spice_channel_flush_async(SPICE_CHANNEL(s->inputs), NULL, flushed, NULL);
    while (!s->lost) {
        snag_spice_poll();
        if (s->lost) break;
        int state = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(s->inputs), "snag-flushed"));
        if (state > 0) return reply(result, true, "SPICE input sent. Use watch to verify.");
        if (state < 0 || snag_monotonic_ms() - start >= app->session.max_wait_ms) break;
        interrupted = pump(app, 5u);
        if (interrupted) break;
    }
failed:
    s->lost = true;
    if (reply(result, false, "SPICE input incomplete; reconnect before retrying.") < 0)
        return -1;
    return interrupted == 2 ? 2 : 0;
}

static int
share_folder(struct snag_spice *s, const char *path, bool writable, json_t **result)
{
    if (s->folder) return reply(result, false, "Use unshare before changing the folder.");
    if (!s->dav) {
        return reply(result, false, "No WebDAV channel. Check org.spice-space.webdav.0 and "
            "SPICE client WebDAV support.");
    }
    s->folder = g_strdup(path);
    s->writable = writable;
    g_object_set(s->session, "shared-dir", path, "share-dir-ro", !writable, NULL);
    if (!spice_channel_connect(s->dav)) {
        unshare(s);
        return reply(result, false, "Could not open the SPICE WebDAV channel.");
    }
    return reply(result, true, writable ? "Offering read-write WebDAV folder. Check spice-webdavd "
        "in the guest." : "Offering read-only WebDAV folder. Check spice-webdavd in the guest.");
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

static int
change_cd(struct app_state *app, struct snag_spice *s, const char *path, json_t **result)
{
    if (path && s->cd) return reply(result, false, "Use eject before inserting another ISO.");
    if (!path && !s->cd) return reply(result, false, "No CD to eject.");
    SpiceUsbDeviceManager *usb = s->usb;
    if (path && !usb_free(s)) {
        return reply(result, false, "No free usbredir channel. Check USB redirection on the VM "
            "and the SPICE client.");
    }
    g_object_set_data(G_OBJECT(usb), "snag-cd", NULL);
    if (path) {
        s->iso = g_strdup(path);
        if (!spice_usb_device_manager_create_shared_cd_device(usb, s->iso, NULL)) {
            g_clear_pointer(&s->iso, g_free);
            return reply(result, false, "Cannot open the ISO as a USB CD.");
        }
    } else {
        if (!spice_usb_device_manager_is_device_connected(usb, s->cd))
            return reply(result, false, "CD already disconnected.");
        spice_usb_device_manager_disconnect_device_async(usb, s->cd, NULL, cd_finished, NULL);
    }
    uint64_t start = snag_monotonic_ms();
    bool created = false;
    int interrupted = 0;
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
            if (path && s->cd) return reply(result, true, "USB CD redirected. Verify in guest.");
            if (!path && !s->cd) return reply(result, true, "USB CD ejected.");
        }
        if (state < 0 || snag_monotonic_ms() - start >= app->session.max_wait_ms) break;
        interrupted = pump(app, 5u);
        if (interrupted) break;
    }
    s->lost = true;
    if (reply(result, false, "CD operation incomplete. Client disconnected; reconnect.") < 0)
        return -1;
    return interrupted == 2 ? 2 : 0;
}

static int
media(struct app_state *app, struct snag_spice *s, const json_t *args, const char *action,
    json_t **result)
{
    if (snag_string_in(action, "unshare eject")) {
        if (!snag_json_exact_keys(args, "action client"))
            return reply(result, false, "Supply only action and client.");
        if (!strcmp(action, "eject")) return change_cd(app, s, NULL, result);
        if (!s->folder) return reply(result, false, "No folder shared.");
        unshare(s);
        return reply(result, true, "WebDAV folder withdrawn.");
    }
    bool share = !strcmp(action, "share"), writable;
    char error[512] = {0};
    if (!snag_json_arg_keys(args, "action client path", share ? "writable" : "", error,
            sizeof(error)) ||
        !snag_json_arg_bool(args, "writable", false, &writable, error, sizeof(error)))
        return reply(result, false, error);
    const char *path = snag_json_bounded_string(json_object_get(args, "path"), SNAG_PATH_MAX_BYTES);
    char *real = path && *path == '/' && path[1] ? snag_realpath(path) : NULL;
    int fd = real && !strcmp(path, real) ? snag_open_inspect_path("/", path) : -1;
    free(real);
    struct stat st;
    bool valid = fd >= 0 && fstat(fd, &st) == 0 &&
        (share ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
    if (valid && !share) {
        /* SPICE accepts arbitrary files. Check the ISO 9660 or UDF volume
         * identifier at sector 16 before offering any bytes to the guest. */
        char id[5];
        valid = st.st_size >= 17 * 2048 && snag_pread(fd, id, sizeof(id), 16 * 2048 + 1) == 5 &&
            (!memcmp(id, "CD001", 5) || !memcmp(id, "BEA01", 5));
    }
    if (fd >= 0) close(fd);
    if (!valid) return reply(result, false, "Use a canonical absolute path without symlinks: "
        "a dedicated directory for share or a regular ISO 9660/UDF image for insert.");
    if (share) return share_folder(s, path, writable, result);
    return change_cd(app, s, path, result);
}

static int
list_clients(struct snag_spice *head, json_t **result)
{
    json_t *clients = json_array();
    if (!clients) return -1;
    for (struct snag_spice *s = head; s; s = s->next) {
        gboolean opened = FALSE;
        if (s->dav) g_object_get(s->dav, "port-opened", &opened, NULL);
        json_t *entry = json_pack("{s:s,s:s,s:i,s:i,s:b,s:b,s:s?,s:b,s:i,s:s?}",
            "client", s->name, "socket", s->path, "width", s->rgb ? s->width : 0,
            "height", s->rgb ? s->height : 0, "webdav", s->dav != NULL,
            "guest_port_open", opened, "folder", s->folder, "writable", s->writable,
            "usb_free", usb_free(s), "iso", s->iso);
        if (json_array_append_new(clients, entry) < 0) {
            json_decref(clients);
            return -1;
        }
    }
    char *text = json_dumps(clients, JSON_COMPACT);
    json_decref(clients);
    if (!text) return -1;
    int rc = reply(result, true, text);
    free(text);
    return rc;
}

int
snag_spice_tool(struct app_state *app, const struct snag_response_item *call, json_t **result)
{
    if (app->session.active_read_only || snag_goal_scope_active(&app->session))
        return reply(result, false, "SPICE unavailable in this turn.");
    const json_t *args = call->arguments;
    const char *action = snag_json_bounded_string(json_object_get(args, "action"), 10);
    if (!action) return reply(result, false, "SPICE requires an action.");
    /* Callbacks only flag a lost peer: remove it between calls, never while a
     * watch or input operation is iterating the same set of clients. */
    if (app->spice) snag_spice_poll();
    struct snag_spice **slot = &app->spice;
    while (*slot) {
        if ((*slot)->lost) close_client(slot);
        else slot = &(*slot)->next;
    }
    if (!strcmp(action, "list")) {
        if (!snag_json_exact_keys(args, "action"))
            return reply(result, false, "list takes only action.");
        return list_clients(app->spice, result);
    }
    bool watch = !strcmp(action, "watch");
    const char *name = snag_json_bounded_string(json_object_get(args, "client"),
        SNAG_CONFIG_PROVIDER_NAME_MAX);
    bool all = watch && name && !strcmp(name, "*");
    if (!all && !snag_config_name_valid(name))
        return reply(result, false, "Supply a client name (1-63 ASCII letters, digits, ._-).");
    slot = &app->spice;
    while (*slot && !all && strcmp((*slot)->name, name)) slot = &(*slot)->next;
    char error[512] = {0};
    if (!strcmp(action, "connect")) {
        if (!snag_json_arg_keys(args, "action client socket", "", error, sizeof(error)))
            return reply(result, false, error);
        if (*slot) return reply(result, false, "SPICE client name already in use.");
        const char *path = snag_json_bounded_string(json_object_get(args, "socket"),
            sizeof(((struct sockaddr_un *)0)->sun_path) - 1u);
        const char *why = connect_console(app, name, path);
        if (why) return reply(result, false, why);
        int rc = capture(app, app->spice, args, false, false, result);
        if (!app->spice->rgb) close_client(&app->spice);
        return rc;
    }
    if (watch) {
        if (!snag_json_arg_keys(args, "action client", "frames interval_ms wait_ms padding",
                error, sizeof(error))) return reply(result, false, error);
        return capture(app, *slot, args, true, all, result);
    }
    if (!*slot) return reply(result, false, "No matching SPICE client. Use connect first.");
    if (snag_string_in(action, "disconnect screen")) {
        if (!snag_json_exact_keys(args, "action client"))
            return reply(result, false, "Supply only action and client.");
        if (!strcmp(action, "screen")) return capture(app, *slot, args, false, false, result);
        close_client(slot);
        return reply(result, true, "SPICE disconnected.");
    }
    int rc = snag_string_in(action, "share unshare insert eject")
        ? media(app, *slot, args, action, result)
        : input(app, *slot, args, action, result);
    if ((*slot)->lost) close_client(slot);
    return rc;
}
