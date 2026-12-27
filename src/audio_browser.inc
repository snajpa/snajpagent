/* SPDX-License-Identifier: GPL-2.0-only */
#include "web_audio.h"
#ifdef __ANDROID__
#include "session_host.h"
#endif
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

static int
browser_block(int fd, void *data, size_t length, bool write_block, int timeout)
{
    unsigned char *p = data;
    struct pollfd ready = {.fd = fd, .events = write_block ? POLLOUT : POLLIN};
    while (length) {
        int rc = poll(&ready, 1u, timeout);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0 || !(ready.revents & ready.events)) return -1;
        ssize_t n = write_block ? write(fd, p, length) : read(fd, p, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        length -= (size_t)n;
        timeout = 3000;
    }
    return 0;
}

static void *
browser_callbacks(void *arg)
{
    struct snag_audio_device *owner = arg;
    unsigned char mode = owner->capture ? owner->playback ? 3u : 1u : 2u;
    int fd = owner->browser_fd;
    int timeout = 60000; /* Allow time for the permission prompt. */
    if (!browser_block(fd, &mode, 1u, true, 3000)) for (;;) {
        unsigned char block[SNAG_WEB_BLOCK];
        if (browser_block(fd, block, sizeof(block), false, timeout)) break;
        timeout = 3000;
        unsigned int gate = atomic_load(&owner->mute);
        uint32_t echoed = 0u;
        for (size_t i = 0u; i < 4u; ++i) echoed |= (uint32_t)block[i] << (8u * i);
        int16_t input[SNAG_WEB_FRAMES], output[2u * SNAG_WEB_FRAMES] = {0};
        for (size_t i = 0u; i < SNAG_WEB_FRAMES; ++i) {
            size_t j = 4u + 2u * i;
            input[i] = echoed == gate && !(gate & 1u) ?
                (int16_t)(block[j] | block[j + 1u] << 8u) : 0;
        }
        callback(&owner->device, output, input, SNAG_WEB_FRAMES);
        gate = atomic_load(&owner->mute);
        for (size_t i = 0u; i < 4u; ++i) block[i] = (unsigned char)(gate >> (8u * i));
        for (size_t i = 0u; i < SNAG_WEB_FRAMES; ++i) {
            uint16_t sample = (uint16_t)(owner->channels == 1u ? output[i] :
                (output[2u * i] + output[2u * i + 1u]) / 2);
            block[4u + 2u * i] = (unsigned char)sample;
            block[5u + 2u * i] = (unsigned char)(sample >> 8u);
        }
        if (browser_block(fd, block, sizeof(block), true, timeout)) break;
    }
    atomic_store(&owner->fault, SNAG_AUDIO_DEVICE_FAULT);
    (void)shutdown(fd, SHUT_RDWR);
    return NULL;
}

int
snag_audio_open_web(const char *id, bool capture, bool playback, unsigned int channels,
    struct snag_audio_device **out, char *error, size_t size)
{
    *out = NULL;
    if (strlen(id) != SNAG_ID_HEX_LEN || !snag_hex_is_lower(id, SNAG_ID_HEX_LEN) ||
        (channels != 1u && channels != 2u)) return -1;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    (void)snprintf(address.sun_path, sizeof(address.sun_path), SNAG_WEB_PATH, id);
    int fd = -1;
#ifdef __ANDROID__
    address.sun_path[0] = 0;
#else
    char dir[sizeof(address.sun_path)];
    (void)snprintf(dir, sizeof(dir), SNAG_WEB_DIR "%s", id);
    struct stat st;
    if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077))
        goto fail;
#endif
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || snag_fd_cloexec(fd) < 0 ||
        connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) goto fail;
#ifdef __ANDROID__
    if (snag_session_peer_verify(fd) != 1) goto fail;
#endif
    struct snag_audio_device *owner = audio_buffers(capture, playback, channels);
    if (!owner) goto fail;
    owner->browser_fd = fd;
    owner->device.pUserData = owner;
    if (pthread_create(&owner->browser, NULL, browser_callbacks, owner)) {
        snag_audio_close(owner);
        goto fail;
    }
    owner->browser_started = true;
    *out = owner;
    return 0;
fail:
    if (fd >= 0) (void)close(fd);
    return snag_errorf(error, size, "Browser audio unavailable; reconnect the web terminal.");
}
