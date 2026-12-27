/* SPDX-License-Identifier: GPL-2.0-only */
#include "app_internal.h"
#include "media.h"

#include <limits.h>
#include <png.h>
#include <spice-client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Primary display coordinates, with exclusive right and bottom edges. */
struct rect {
    int x, y, right, bottom;
};

struct snag_spice {
    SpiceSession *session;
    SpiceChannel *main, *display;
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
channel_event(SpiceChannel *channel, SpiceChannelEvent event, struct snag_spice *s)
{
    if (event == SPICE_CHANNEL_OPENED) {
        if (SPICE_IS_INPUTS_CHANNEL(channel)) s->ready = true;
    } else if (event != SPICE_CHANNEL_NONE) {
        s->lost = true;
    }
}

static void
new_channel(SpiceSession *session, SpiceChannel *channel, struct snag_spice *s)
{
    (void)session;
    int id;
    g_object_get(channel, "channel-id", &id, NULL);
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
    if (channel == s->main || channel == s->display || (void *)channel == s->inputs)
        s->lost = true;
}

void
snag_spice_poll(struct snag_spice *s)
{
    /* A busy guest must still let the owner service its terminal and steering. */
    uint64_t start = snag_monotonic_ms();
    while (!s->lost && g_main_context_iteration(NULL, FALSE)) {
        if (snag_monotonic_ms() - start >= 5u) break;
    }
}

void
snag_spice_close(struct snag_spice **slot)
{
    struct snag_spice *s = *slot;
    if (!s) return;
    *slot = NULL;
    GList *channels = spice_session_get_channels(s->session);
    for (GList *p = channels; p; p = p->next)
        g_signal_handlers_disconnect_by_data(p->data, s);
    g_list_free(channels);
    g_signal_handlers_disconnect_by_data(s->session, s);
    spice_session_disconnect(s->session);
    g_object_unref(s->session);
    /* spice_session_disconnect queues channel destruction as a GLib idle. */
    s->lost = false;
    snag_spice_poll(s);
    g_main_context_release(g_main_context_default());
    free(s->rgb);
    free(s);
}

static const char *
connect_console(struct app_state *app)
{
    const char *path = app->config->spice_socket;
    /* spice-client-glib dispatches on the process default context. Keep it on
     * the owner's thread, including callbacks between successive tool calls. */
    if (!g_main_context_acquire(g_main_context_default()))
        return "SPICE is busy in another owner. Disconnect that console first.";
    struct snag_spice *s = calloc(1, sizeof(*s));
    if (!s) {
        g_main_context_release(g_main_context_default());
        return "Out of memory opening SPICE.";
    }
    app->spice = s;
    s->session = spice_session_new();
    g_object_set(s->session, "unix-path", path, "proxy", "", "enable-audio", FALSE,
        "enable-usbredir", FALSE, "enable-smartcard", FALSE, "gl-scanout", FALSE, NULL);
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
save_frame(struct app_state *app, struct rect r, uint64_t elapsed, json_t *parts,
    size_t *remaining, char *error, size_t size)
{
    struct snag_spice *s = app->spice;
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
    int rc = snag_media_save(app->session.dir_fd, png, len, "image/png", &asset, error, size);
    free(png);
    if (rc < 0) return -1;
    char note[320];
    int mode;
    g_object_get(s->main, "mouse-mode", &mode, NULL);
    (void)snprintf(note, sizeof(note),
        "VM +%llu ms; screen %dx%d; x=%d y=%d width=%d height=%d; pointer=%s; asset:%s",
        (unsigned long long)elapsed, s->width, s->height, r.x, r.y, w, h,
        mode == SPICE_MOUSE_MODE_CLIENT ? "absolute" : "unavailable",
        snag_json_string(asset, "id"));
    if (json_array_append_new(parts,
            json_pack("{s:s,s:s}", "type", "input_text", "text", note)) < 0 ||
        json_array_append_new(parts,
            json_pack("{s:s,s:O}", "type", "input_image", "asset", asset)) < 0) {
        (void)snag_media_discard(app->session.dir_fd, asset);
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
    struct snag_spice *before = app->spice;
    int rc = snag_app_active_input_pump(app, delay);
    if (rc) return rc;
    if (before != app->spice) return 1;
    /* The noninteractive input pump services pending work without waiting. */
    if (app->execute || app->input_closed) return snag_sleep_ms(delay);
    return 0;
}

static int
capture(struct app_state *app, const json_t *args, bool watch, json_t **result)
{
    uint64_t limit = app->session.max_wait_ms;
    uint64_t wait = MIN(limit, 5000u), interval = 0, frames = 1, padding = 0;
    char error[512] = {0};
    if (!snag_json_arg_keys(args, "action", watch ? "frames interval_ms wait_ms padding" : "",
            error, sizeof(error))) return reply(result, false, error);
    if (watch &&
        (!snag_json_arg_uint(args, "frames", 1, 1, 8, &frames, error, sizeof(error)) ||
            !snag_json_arg_uint(args, "wait_ms", MIN(limit, 1000u), 0, limit, &wait, error,
                sizeof(error)) ||
            !snag_json_arg_uint(args, "interval_ms", 100, 1, UINT32_MAX, &interval, error,
                sizeof(error)) ||
            !snag_json_arg_uint(args, "padding", 0, 0, INT_MAX, &padding, error, sizeof(error))))
        return reply(result, false, error);
    if (watch && !app->spice) return reply(result, false, "Start with a SPICE screen call.");
    if (!app->spice) {
        const char *why = connect_console(app);
        if (why) return reply(result, false, why);
    }
    struct snag_spice *s = app->spice;
    json_t *parts = json_array();
    size_t remaining = SNAG_MEDIA_REQUEST_MAX;
    uint64_t start = snag_monotonic_ms();
    int interrupted = 0;
    if (!parts) return -1;
    for (;;) {
        snag_spice_poll(s);
        if (s->lost) {
            snag_errorf(error, sizeof(error), "SPICE connection lost. Reopen with screen.");
            break;
        }
        uint64_t now = snag_monotonic_ms();
        SpiceDisplayPrimary p;
        if (now - s->last_frame >= interval && primary(s, &p)) {
            struct rect crop;
            int changed = sample(s, &p, !watch, (int)padding, &crop);
            if (changed < 0) {
                snag_errorf(error, sizeof(error), "Unsupported or oversized SPICE primary.");
                break;
            }
            if (changed) {
                if (save_frame(app, crop, now - start, parts, &remaining, error, sizeof(error)) < 0)
                    break;
                s->last_frame = now;
                if (json_array_size(parts) / 2 >= frames) break;
            }
        }
        now = snag_monotonic_ms();
        if (now - start >= wait) {
            if (!watch) snag_errorf(error, sizeof(error), "SPICE screen timed out.");
            break;
        }
        unsigned int delay = (unsigned int)MIN(wait - (now - start), 10u);
        if (watch) delay = MIN(delay, interval);
        if (now - s->last_frame < interval)
            delay = MIN(delay, interval - (now - s->last_frame));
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
    /* Discard the unpublished baseline along with its frames. */
    snag_spice_close(&app->spice);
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
input(struct app_state *app, const json_t *args, const char *action, json_t **result)
{
    const char *text = NULL;
    unsigned int code = 0, mask = 0;
    int button = 0;
    uint64_t x = 0, y = 0;
    char error[512] = {0};
    if (!strcmp(action, "key")) {
        const char *key;
        if (!snag_json_arg_keys(args, "action key", "", error, sizeof(error)) ||
            !snag_json_arg_text(args, "key", 1, SNAG_MAX_TOOL_ARGUMENTS, false, &key, error,
                sizeof(error))) return reply(result, false, error);
        code = chord(key, &mask);
        if (!code) return reply(result, false, "Unknown key or invalid modifier chord.");
    } else if (!strcmp(action, "type")) {
        if (!snag_json_arg_keys(args, "action text", "", error, sizeof(error)) ||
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
        if (!snag_json_arg_keys(args, "action x y", click ? "button" : "", error, sizeof(error)) ||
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
    struct snag_spice *s = app->spice;
    if (!s || !s->rgb) {
        return reply(result, false, "Request a SPICE screen before input.");
    }
    uint64_t start = snag_monotonic_ms();
    int interrupted = 0;
    snag_spice_poll(s);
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
        snag_spice_poll(s);
        if (s->lost) break;
        int state = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(s->inputs), "snag-flushed"));
        if (state > 0) return reply(result, true, "SPICE input sent. Use watch to verify.");
        if (state < 0 || snag_monotonic_ms() - start >= app->session.max_wait_ms) break;
        interrupted = pump(app, 5u);
        if (interrupted) break;
    }
failed:
    snag_spice_close(&app->spice);
    if (reply(result, false, "SPICE input incomplete; check screen before retrying.") < 0)
        return -1;
    return interrupted == 2 ? 2 : 0;
}

int
snag_spice_tool(struct app_state *app, const struct snag_response_item *call, json_t **result)
{
    if (!app->config->spice_socket[0] || app->session.active_read_only ||
        snag_goal_scope_active(&app->session))
        return reply(result, false, "SPICE unavailable in this configuration or turn.");
    const json_t *args = call->arguments;
    const char *action = snag_json_bounded_string(json_object_get(args, "action"), 10);
    if (!action) return reply(result, false, "SPICE requires an action.");
    if (!strcmp(action, "disconnect")) {
        if (!snag_json_exact_keys(args, "action"))
            return reply(result, false, "disconnect takes only action.");
        snag_spice_close(&app->spice);
        return reply(result, true, "SPICE disconnected.");
    }
    if (snag_string_in(action, "screen watch"))
        return capture(app, args, !strcmp(action, "watch"), result);
    return input(app, args, action, result);
}
