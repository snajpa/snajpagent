/* SPDX-License-Identifier: GPL-2.0-only */
/* Private same-user stream from the current session's device. The display,
 * device and one pending browser callback form a single revocable lease. */
static int
web_audio_listen(struct snag_web *s)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (snag_random_id(s->device) < 0) return -1;
#ifndef __ANDROID__
    (void)snprintf(s->directory, sizeof(s->directory), SNAG_WEB_DIR "%s", s->device);
    if (mkdir(s->directory, 0700) < 0) {
        s->directory[0] = 0;
        return -1;
    }
#endif
    (void)snprintf(address.sun_path, sizeof(address.sun_path), SNAG_WEB_PATH, s->device);
#ifdef __ANDROID__
    address.sun_path[0] = 0;
#endif
    s->devices = snag_socket_open(AF_UNIX, SOCK_STREAM, 0);
    if (s->devices < 0 || bind(s->devices, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(s->devices, 1) < 0) return -1;
    return 0;
}

static void
web_audio_stop(struct snag_web *s)
{
    if (s->audio < 0) return;
    (void)snag_socket_close(s->audio);
    s->audio = -1;
    if (s->display && s->audio_mode)
        (void)snag_buf_printf(&s->display->out, "{\"audio\":0}\n");
    s->audio_mode = 0u;
    if (s->callback) {
        (void)empty(s->callback, "409 Conflict");
        s->callback = NULL;
    }
    memset(s->pcm, 0, sizeof(s->pcm));
}

static void
web_audio_close(struct snag_web *s)
{
    web_audio_stop(s);
    if (s->devices >= 0) (void)snag_socket_close(s->devices);
    if (s->directory[0]) {
        char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
        (void)snprintf(path, sizeof(path), SNAG_WEB_PATH, s->device);
        (void)unlink(path);
        (void)rmdir(s->directory);
    }
}

static int
web_audio_request(struct snag_web *s, struct client *c, const char *id)
{
    if (!s->audio_mode || !id || strcmp(id, s->stream)) return empty(c, "409 Conflict");
    if (!c->length) {
        web_audio_stop(s);
        return empty(c, "200 OK");
    }
    if (s->callback || c->length != SNAG_WEB_BLOCK) return empty(c, "400 Bad Request");
    s->callback = c;
    s->sent = s->received = 0u;
    return 0;
}

static int
web_audio_io(struct snag_web *s, short events)
{
    if (events & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    struct client *c = s->callback;
    if (!s->audio_mode) {
        if (snag_socket_recv(s->audio, &s->audio_mode, 1u) != 1 ||
            !s->audio_mode || s->audio_mode > 3u) return -1;
        (void)snprintf(s->stream, sizeof(s->stream), "%lu", ++s->generation);
        return snag_buf_printf(&s->display->out, "{\"audio\":%u,\"stream\":\"%s\"}\n",
            (unsigned int)s->audio_mode, s->stream);
    }
    if (!c) return -1;
    if (events & POLLOUT) {
        ssize_t n = snag_socket_send(s->audio, c->in.data + c->body + s->sent,
            SNAG_WEB_BLOCK - s->sent);
        if (n <= 0) return -1;
        s->sent += (size_t)n;
    }
    if (events & POLLIN) {
        ssize_t n = snag_socket_recv(s->audio, s->pcm + s->received, SNAG_WEB_BLOCK - s->received);
        if (n <= 0 || s->sent != SNAG_WEB_BLOCK) return -1;
        s->received += (size_t)n;
        if (s->received == SNAG_WEB_BLOCK) {
            s->callback = NULL;
            return reply(c, "200 OK", "application/octet-stream", s->pcm, sizeof(s->pcm));
        }
    }
    return 0;
}
