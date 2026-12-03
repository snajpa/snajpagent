/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise real backend conversion, duplex buffering and the application
 * callback. No context or physical device is initialized or started. */
#include "../src/audio_device.c"
#include <assert.h>
#include <stdio.h>

#if SNAJPAGENT_AUDIO_DEVICE
static struct snag_audio_device *
backend(bool fixed, unsigned int channels, ma_format format)
{
    struct snag_audio_device *owner = audio_buffers(true, true, channels);
    assert(owner);
    ma_device *device = &owner->device;
    device->pUserData = owner;
    int16_t input[480] = {0}, output[960];
    callback(device, output, input, 480u);
    assert(snag_audio_mute(owner, false) == 0);
    device->pContext = &owner->context;
    device->type = ma_device_type_duplex;
    /* Single-threaded fixture initialization; production sets these in init. */
    device->state.value = ma_device_state_started;
    device->onData = callback;
    device->onNotification = notification;
    device->noFixedSizedCallback = !fixed;
    device->sampleRate = 24000u;
    device->capture.format = device->capture.internalFormat = ma_format_s16;
    device->capture.channels = device->capture.internalChannels = 1u;
    device->capture.internalSampleRate = 24000u;
    device->playback.format = ma_format_s16;
    device->playback.internalFormat = format;
    device->playback.channels = device->playback.internalChannels = channels;
    device->playback.internalSampleRate = 24000u;
    device->playback.inputCacheCap = 480u;
    device->playback.pInputCache = calloc(480u * channels, sizeof(int16_t));
    assert(device->playback.pInputCache);
    if (fixed) {
        /* Match ma_device_init's initial fixed-callback cache state. */
        device->capture.intermediaryBufferCap = device->capture.intermediaryBufferLen = 480u;
        device->playback.intermediaryBufferCap = 480u;
        device->capture.pIntermediaryBuffer = calloc(480u, sizeof(int16_t));
        device->playback.pIntermediaryBuffer = calloc(480u * channels, sizeof(int16_t));
        assert(device->capture.pIntermediaryBuffer && device->playback.pIntermediaryBuffer);
    }
    assert(ma_device_set_master_volume(device, 1.0f) == MA_SUCCESS);
    ma_data_converter_config config = ma_data_converter_config_init(
        ma_format_s16, ma_format_s16, 1u, 1u, 24000u, 24000u);
    assert(ma_data_converter_init(&config, NULL, &device->capture.converter) == MA_SUCCESS);
    config = ma_data_converter_config_init(
        ma_format_s16, format, channels, channels, 24000u, 24000u);
    assert(ma_data_converter_init(&config, NULL, &device->playback.converter) == MA_SUCCESS);
    assert(ma_duplex_rb_init(ma_format_s16, 1u, 24000u, 24000u, 480u, NULL,
               &device->duplexRB) == MA_SUCCESS);
    /* Consume initialization padding to represent a depleted live ring. */
    ma_pcm_rb *ring = &device->duplexRB.rb;
    assert(ma_pcm_rb_seek_read(ring, ma_pcm_rb_available_read(ring)) == MA_SUCCESS);
    snag_audio_fixture_period(owner, 480u);
    return owner;
}

static void
release_backend(struct snag_audio_device *owner)
{
    ma_device *device = &owner->device;
    ma_data_converter_uninit(&device->capture.converter, NULL);
    ma_data_converter_uninit(&device->playback.converter, NULL);
    assert(ma_duplex_rb_uninit(&device->duplexRB) == MA_SUCCESS);
    free(device->playback.pInputCache);
    free(device->capture.pIntermediaryBuffer);
    free(device->playback.pIntermediaryBuffer);
    snag_audio_close(owner);
}

static void
capture(struct snag_audio_device *owner, unsigned int frames)
{
    int16_t input[480] = {0};
    if (frames)
        assert(ma_device_handle_backend_data_callback(&owner->device, NULL, input, frames) ==
               MA_SUCCESS);
}

static void
pull(struct snag_audio_device *owner, void *output)
{
    assert(ma_device_handle_backend_data_callback(&owner->device, output, NULL, 480u) ==
           MA_SUCCESS);
}

static void
underrun(bool fixed, unsigned int channels, unsigned int available)
{
    struct snag_audio_device *owner = backend(fixed, channels, ma_format_s16);
    int16_t source[1920], output[960];
    for (unsigned int i = 0u; i < 960u * channels; ++i) source[i] = (int16_t)(1000u + i);
    assert(snag_audio_play(owner, source, 960u) == 960u);
    snag_audio_finish(owner);
    capture(owner, available);
    for (unsigned int i = 0u; i < 480u * channels; ++i) output[i] = -23131;
    pull(owner, output);
    for (unsigned int i = 0u; i < 480u * channels; ++i)
        assert(output[i] == (i < available * channels ? source[i] : 0));
    /* Repeated backend requests without capture preserve all remaining speech. */
    uint32_t delivered = snag_audio_delivered(owner);
    uint32_t queued = snag_pcm_available(&owner->output);
    uint64_t clock = owner->capture_clock;
    memset(output, 0x5a, sizeof(output));
    pull(owner, output);
    for (unsigned int i = 0u; i < 480u * channels; ++i) assert(output[i] == 0);
    assert(snag_audio_delivered(owner) == delivered);
    assert(snag_pcm_available(&owner->output) == queued && owner->capture_clock == clock);
    /* Capture recovery and ring wrap must emit the original tail exactly once. */
    unsigned int through = available * channels;
    for (unsigned int cycle = 0u; cycle < 12u; ++cycle) {
        capture(owner, 480u);
        memset(output, 0x5a, sizeof(output));
        pull(owner, output);
        for (unsigned int i = 0u; i < 480u * channels; ++i) {
            if (through < 960u * channels) assert(output[i] == source[through++]);
            else assert(output[i] == 0);
        }
        int16_t captured[480];
        (void)snag_audio_capture(owner, captured, 480u, NULL);
    }
    assert(through == 960u * channels);
    assert(snag_audio_delivered(owner) == 960u && !snag_audio_fault(owner));
    release_backend(owner);
}

static void
converted_tail(ma_format format)
{
    struct snag_audio_device *owner = backend(true, 2u, format);
    int16_t source[1920];
    for (unsigned int i = 0u; i < 1920u; ++i) source[i] = 16384;
    assert(snag_audio_play(owner, source, 960u) == 960u);
    snag_audio_finish(owner);
    capture(owner, 128u);
    union {
        float floating[960];
        uint8_t bytes[3840];
    } output;
    memset(&output, 0x5a, sizeof(output));
    pull(owner, &output);
    for (unsigned int i = 0u; i < 960u; ++i) {
        if (format == ma_format_f32) assert(output.floating[i] == (i < 256u ? 0.5f : 0.0f));
        else assert(output.bytes[i] == (i < 256u ? 192u : 128u));
    }
    release_backend(owner);
}
static void
capture_overrun(bool fixed)
{
    struct snag_audio_device *owner = backend(fixed, 1u, ma_format_s16);
    int16_t input[480] = {0}, output[480], captured[480];
    ma_pcm_rb *ring = &owner->device.duplexRB.rb;
    assert(ma_pcm_rb_available_write(ring) == 2400u);
    /* Filling the ring exactly is valid, including after its pointers wrap. */
    for (unsigned int cycle = 0u; cycle < 3u; ++cycle) {
        for (unsigned int i = 0u; i < 5u; ++i) capture(owner, 480u);
        assert(ma_pcm_rb_available_write(ring) == 0u && !snag_audio_fault(owner));
        if (cycle == 2u) break;
        for (unsigned int i = 0u; i < 5u; ++i) {
            pull(owner, output);
            (void)snag_audio_capture(owner, captured, 480u, NULL);
        }
    }
    assert(ma_device_handle_backend_data_callback(&owner->device, NULL, input, 480u) ==
           MA_NO_SPACE);
    assert(snag_audio_fault(owner) == SNAG_AUDIO_CAPTURE_LOST);
    /* An apparently contiguous prefix is no longer available as intact source. */
    uint32_t position = UINT32_MAX;
    assert(!snag_audio_capture(owner, captured, 480u, &position) && position == UINT32_MAX);
    assert(!snag_audio_play(owner, input, 480u));
    memset(output, 0x5a, sizeof(output));
    pull(owner, output);
    for (unsigned int i = 0u; i < 480u; ++i) assert(!output[i]);
    release_backend(owner);
}
#endif /* SNAJPAGENT_AUDIO_DEVICE */

int
main(void)
{
#if SNAJPAGENT_AUDIO_DEVICE
    unsigned int available[] = {0u, 128u, 480u};
    for (unsigned int fixed = 0u; fixed < 2u; ++fixed)
        for (unsigned int channels = 1u; channels <= 2u; ++channels)
            for (size_t i = 0u; i < sizeof(available) / sizeof(*available); ++i)
                underrun(fixed != 0u, channels, available[i]);
    converted_tail(ma_format_f32);
    converted_tail(ma_format_u8);
    capture_overrun(false);
    capture_overrun(true);
    puts("test_audio_backend: ok (duplex underrun, conversion, recovery, capture failure)");
#else
    puts("test_audio_backend: skipped (device support disabled)");
#endif
    return 0;
}
