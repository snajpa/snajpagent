/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise real backend conversion, duplex buffering and the application
 * callback. No context or physical device is initialized or started. */
#if SNAJPAGENT_AUDIO_DEVICE
#include "../src/miniaudio.c"
#undef MINIAUDIO_IMPLEMENTATION
#endif
#include "../src/audio_device.c"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#if SNAJPAGENT_AUDIO_DEVICE
static void
reference_partition(unsigned int channels)
{
    enum { SOURCE = 144000, TOTAL = SOURCE + 1440 };
    const uint32_t blocks[] = {240u, 480u, 733u, 960u, 1920u, 4096u};
    int16_t *input = calloc(TOTAL, sizeof(*input));
    int16_t *expected = calloc(TOTAL, sizeof(*expected));
    int16_t *captured = calloc(TOTAL, sizeof(*captured));
    assert(input && expected && captured);
    uint32_t random = 0x7d984ac3;
    double previous = 0;
    for (size_t i = 0u; i < SOURCE; ++i) {
        random = random * 1664525u + 1013904223u;
        previous = previous * 0.75 + ((int)(random >> 16) - 32768) / 32.0;
        input[i] = (int16_t)previous;
    }
    for (size_t test = 0u; test < sizeof(blocks) / sizeof(*blocks); ++test) {
        struct snag_audio_device *owner = audio_buffers(true, true, channels);
        assert(owner);
        owner->device.pUserData = owner;
        snag_audio_fixture_period(owner, blocks[test]);
        int16_t silence[480] = {0}, output[8192], reference[8192], block[4096];
        /* Keep the same initial capture coordinate for every partition. */
        snag_audio_fixture_io(owner, output, silence, 480u);
        assert(!snag_audio_mute(owner, false));
        size_t made = 0u;
        for (size_t at = 0u; at < TOTAL;) {
            uint32_t count = (uint32_t)(TOTAL - at);
            if (count > blocks[test]) count = blocks[test];
            for (size_t i = 0u; i < count; ++i) {
                size_t position = at + i;
                bool on = (position >= 18000u && position < 39600u) ||
                          (position >= 60000u && position < 86400u);
                int16_t value = on ? (int16_t)(1800 * sin(
                    2 * 3.141592653589793 * 913 * position / 24000)) : 0;
                reference[i * channels] = value;
                if (channels == 2u) reference[i * channels + 1u] = -value;
            }
            assert(snag_audio_play(owner, reference, count) == count);
            snag_audio_finish(owner);
            snag_audio_fixture_io(owner, output, input + at, count);
            assert(!memcmp(output, reference, count * channels * sizeof(*output)));
            uint32_t taken;
            while ((taken = snag_audio_capture(owner, block, 4096u, NULL))) {
                assert(made + taken <= TOTAL);
                memcpy(captured + made, block, taken * sizeof(*block));
                made += taken;
            }
            assert(!snag_audio_fault(owner));
            at += count;
        }
        assert(made == TOTAL);
        /* Later reference in a large callback cannot filter earlier quiet input. */
        assert(!memcmp(captured + 480u, input, (18000u / 480u * 480u) * sizeof(*input)));
        if (!test) memcpy(expected, captured, TOTAL * sizeof(*expected));
        else assert(!memcmp(expected, captured, TOTAL * sizeof(*expected)));
        snag_audio_close(owner);
    }
    free(input);
    free(expected);
    free(captured);
}

static void
reference_muted_tail(void)
{
    struct snag_audio_device *owner = snag_audio_fixture_duplex();
    assert(owner);
    int16_t input[480], output[480], captured[480];
    for (size_t i = 0u; i < 480u; ++i) input[i] = 100;
    assert(snag_audio_play(owner, input, 480u) == 480u);
    snag_audio_finish(owner);
    snag_audio_fixture_io(owner, output, input, 480u);
    assert(!memcmp(output, input, sizeof(output)));
    assert(!snag_audio_capture(owner, captured, 480u, NULL));
    assert(atomic_load(&owner->echo_until) == 6480u);
    assert(!snag_audio_mute(owner, false));
    for (size_t i = 0u; i < 16u; ++i) {
        snag_audio_fixture_io(owner, output, input, 480u);
        assert(snag_audio_capture(owner, captured, 480u, NULL) == 480u);
        assert(atomic_load(&owner->echo_until) == 6480u);
        for (size_t j = 0u; j < 480u; ++j) {
            assert(output[j] == 0);
            if (i == 15u) assert(captured[j] == input[j]);
        }
    }
    assert(!snag_audio_fault(owner));
    snag_audio_close(owner);
}

static void
reference_pending_capture(void)
{
    for (unsigned int mode = 0u; mode < 3u; ++mode) {
        struct snag_audio_device *owner = snag_audio_fixture_duplex();
        assert(owner);
        int16_t input[480] = {0}, output[480], captured[480];
        snag_audio_fixture_io(owner, output, input, 480u);
        assert(!snag_audio_mute(owner, false));
        owner->device_ready = true;
        ma_atomic_store_32(&owner->device.capture.resetRequest, 1u);
        ma_atomic_store_32(&owner->device.capture.resetAck, mode ? 1u : 0u);
        ma_atomic_store_64(&owner->device.capture.resetBoundary, mode == 2u ? 240u : 480u);
        for (size_t i = 0u; i < 480u; ++i) input[i] = 100;
        assert(snag_audio_play(owner, input, 480u) == 480u);
        snag_audio_finish(owner);
        snag_audio_fixture_io(owner, output, input, 480u);
        assert(!memcmp(output, input, sizeof(output)));
        assert(!snag_audio_capture(owner, captured, 480u, NULL));
        assert(atomic_load(&owner->echo_until) == (mode == 2u ? 6720u : 6960u));
        assert(!snag_audio_fault(owner));
        /* This fixture exercises boundary lookup without initializing a device. */
        owner->device_ready = false;
        snag_audio_close(owner);
    }
}

static void
capture_clock_snapshot(void)
{
    struct snag_audio_device *owner = snag_audio_fixture_duplex();
    assert(owner);
    uint32_t position = 999u;
    uint64_t when = 999u;
    assert(!snag_audio_capture_clock(owner, &position, &when));
    assert(position == 999u && when == 999u);
    int16_t input[480] = {0}, output[480], captured[480];
    snag_audio_fixture_io(owner, output, input, 480u);
    assert(snag_audio_capture_clock(owner, &position, &when) && position == 0u && when);
    assert(!snag_audio_mute(owner, false));
    owner->capture_clock = UINT32_MAX - 239u;
    snag_audio_fixture_io(owner, output, input, 480u);
    assert(snag_audio_capture_clock(owner, &position, &when) && position == UINT32_MAX - 239u);
    assert(snag_audio_capture(owner, captured, 200u, &position) == 200u);
    assert(position == UINT32_MAX - 239u);
    assert(snag_audio_capture(owner, captured + 200, 280u, &position) == 280u);
    assert(position == UINT32_MAX - 39u);
    assert(!atomic_flag_test_and_set(&owner->clock_gate));
    position = 444u;
    when = 555u;
    assert(!snag_audio_capture_clock(owner, &position, &when));
    assert(position == 444u && when == 555u);
    uint64_t before = owner->capture_clock;
    snag_audio_fixture_io(owner, output, input, 480u);
    assert(owner->capture_clock == before + 480u);
    atomic_flag_clear(&owner->clock_gate);
    snag_audio_fixture_io(owner, output, input, 480u);
    assert(snag_audio_capture_clock(owner, &position, &when) && position == 720u);
    assert(!snag_audio_mute(owner, true));
    snag_audio_fixture_io(owner, output, input, 480u);
    assert(snag_audio_capture_clock(owner, &position, &when) && position == 1200u);
    assert(!snag_audio_capture(owner, captured, 480u, NULL));
    snag_audio_close(owner);
}

static void
residual_echo_reference(void)
{
    for (unsigned int channels = 1u; channels <= 2u; ++channels) {
        struct snag_audio_device *owner = audio_buffers(true, true, channels);
        SpeexPreprocessState *control = speex_preprocess_state_init(SNAG_ECHO_FRAMES, 24000);
        int noise = 0;
        assert(owner && control);
        assert(!speex_preprocess_ctl(control, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noise));
        int16_t near[480], far[960] = {0}, attached[480], detached[480];
        uint32_t random = 0x9ea8c125u;
        uint64_t energy = 0u;
        /* With no render history, the residual stage must not attenuate the
         * microphone's DC-filter response as echo. Use normal device settings
         * and compare the same linear output with an unattached postprocessor. */
        for (size_t block = 0u; block < 200u; ++block) {
            if (block == 100u) speex_echo_state_reset(owner->echo);
            for (size_t i = 0u; i < 480u; ++i) {
                random = random * 1103515245u + 12345u;
                double time = (double)(block * 480u + i) / 24000.0;
                near[i] = (int16_t)(75.0 * sin(2.0 * 3.141592653589793 * 217.0 * time) +
                    50.0 * sin(2.0 * 3.141592653589793 * 479.0 * time)) +
                    (int16_t)(((int32_t)(random >> 16u) - 32768) / 1024);
            }
            speex_echo_cancellation(owner->echo, near, far, attached);
            memcpy(detached, attached, sizeof(attached));
            (void)speex_preprocess_run(owner->preprocess, attached);
            (void)speex_preprocess_run(control, detached);
            assert(!memcmp(attached, detached, sizeof(attached)));
            for (size_t i = 0u; i < 480u; ++i) {
                int64_t sample = attached[i];
                energy += (uint64_t)(sample * sample);
            }
        }
        assert(energy > 0u);
        speex_preprocess_state_destroy(control);
        snag_audio_close(owner);
    }
}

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
    ma_device__capture_counters_init(device);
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
    owner->device_ready = false;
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

#ifdef MA_HAS_COREAUDIO
struct coreaudio_test {
    OSStatus status;
    bool allocation_failure;
    unsigned int render_calls;
};

static void *
coreaudio_allocate(size_t size, void *data)
{
    struct coreaudio_test *test = data;
    return test->allocation_failure ? NULL : malloc(size);
}

static OSStatus
coreaudio_render(AudioUnit unit, AudioUnitRenderActionFlags *flags,
    const AudioTimeStamp *time, UInt32 bus, UInt32 frames, AudioBufferList *buffers)
{
    struct coreaudio_test *test = (struct coreaudio_test *)unit;
    (void)flags;
    (void)time;
    (void)bus;
    ++test->render_calls;
    if (test->status) return test->status;
    assert(buffers->mNumberBuffers == 1u && buffers->mBuffers[0].mNumberChannels == 1u);
    assert(buffers->mBuffers[0].mDataByteSize >= frames * sizeof(int16_t));
    int16_t *pcm = buffers->mBuffers[0].mData;
    for (UInt32 i = 0u; i < frames; ++i) pcm[i] = (int16_t)(1000u + i % 200u);
    buffers->mBuffers[0].mDataByteSize = frames * sizeof(int16_t);
    return noErr;
}

static void
coreaudio_capture(bool fixed, unsigned int mode, bool queued)
{
    struct snag_audio_device *owner = backend(fixed, 1u, ma_format_s16);
    ma_device *device = &owner->device;
    struct coreaudio_test test = {0};
    owner->context.allocationCallbacks = ma_allocation_callbacks_init_default();
    owner->context.allocationCallbacks.onMalloc = coreaudio_allocate;
    owner->context.allocationCallbacks.pUserData = &test;
    assert(ma_log_init(NULL, &owner->context.log) == MA_SUCCESS);
    owner->context.pLog = &owner->context.log;
    /* Only the AudioUnit read is synthetic. The real CoreAudio input callback,
     * buffer growth, duplex conversion and application consumer run below. */
    owner->context.coreaudio.AudioUnitRender = (ma_proc)coreaudio_render;
    device->coreaudio.audioUnitCapture = (ma_handle)&test;
    assert(ma_device_realloc_AudioBufferList__coreaudio(device, 480u, ma_format_s16,
               1u, ma_stream_layout_interleaved) == MA_SUCCESS);
    void *first_buffer = device->coreaudio.pAudioBufferList;
    AudioTimeStamp time = {0};
    AudioUnitRenderActionFlags flags = 0;
    int16_t output[480], input[480];
    assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 480u, NULL) == noErr);
    pull(owner, output);
    if (!queued) assert(snag_audio_capture(owner, input, 480u, NULL) == 480u);
    test.status = mode == 1u ? -50 : noErr;
    test.allocation_failure = mode == 2u;
    OSStatus status = ma_on_input__coreaudio(device, &flags, &time, 1u,
        mode == 1u ? 480u : 960u, NULL);
    fprintf(stderr, "CoreAudio capture: fixed=%d mode=%u queued=%d status=%d fault=%d\n",
        fixed, mode, queued, (int)status, snag_audio_fault(owner));
    assert(status == (mode == 1u ? -50 : noErr));
    if (!mode) {
        assert(!snag_audio_fault(owner) && device->coreaudio.audioBufferCapInFrames == 960u);
        for (unsigned int i = 0u; i < 2u; ++i) {
            pull(owner, output);
            assert(snag_audio_capture(owner, input, 480u, NULL) == 480u);
        }
    } else {
        assert(snag_audio_fault(owner) == SNAG_AUDIO_CAPTURE_LOST);
        assert(device->coreaudio.pAudioBufferList == first_buffer);
        assert(device->coreaudio.audioBufferCapInFrames == 480u);
        assert(test.render_calls == (mode == 1u ? 2u : 1u));
        uint32_t position = UINT32_MAX;
        assert(!snag_audio_capture(owner, input, 480u, &position) && position == UINT32_MAX);
        /* A later successful driver read cannot turn the broken source into an
         * apparently contiguous stream, including a queued pre-error prefix. */
        test.status = noErr;
        test.allocation_failure = false;
        assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 480u, NULL) == noErr);
        pull(owner, output);
        assert(snag_audio_fault(owner) == SNAG_AUDIO_CAPTURE_LOST);
        assert(!snag_audio_capture(owner, input, 480u, &position) && position == UINT32_MAX);
    }
    ma_free(device->coreaudio.pAudioBufferList, &owner->context.allocationCallbacks);
    ma_log_uninit(&owner->context.log);
    release_backend(owner);
}

static OSStatus
coreaudio_start(AudioUnit unit)
{
    (void)unit;
    return noErr;
}

static void
coreaudio_clock(bool fixed, unsigned int mode, bool queued)
{
    struct snag_audio_device *owner = backend(fixed, 1u, ma_format_s16);
    ma_device *device = &owner->device;
    struct coreaudio_test test = {0};
    owner->context.allocationCallbacks = ma_allocation_callbacks_init_default();
    assert(ma_log_init(NULL, &owner->context.log) == MA_SUCCESS);
    owner->context.pLog = &owner->context.log;
    owner->context.coreaudio.AudioUnitRender = (ma_proc)coreaudio_render;
    owner->context.coreaudio.AudioOutputUnitStart = (ma_proc)coreaudio_start;
    device->coreaudio.audioUnitCapture = (ma_handle)&test;
    assert(ma_device_realloc_AudioBufferList__coreaudio(device, 480u, ma_format_s16,
               1u, ma_stream_layout_interleaved) == MA_SUCCESS);
    AudioTimeStamp time = {0};
    time.mFlags = kAudioTimeStampSampleTimeValid;
    time.mSampleTime = 24000.25;
    AudioUnitRenderActionFlags flags = 0;
    int16_t output[480], input[480];
    uint32_t position = UINT32_MAX;
    if (mode == 5u) {
        /* Capture can run for several periods before CoreAudio finishes
         * starting playback. No reader drains the duplex ring in this phase. */
        ma_uint32 writable = ma_pcm_rb_available_write(&device->duplexRB.rb);
        ma_device__set_state(device, ma_device_state_starting);
        for (unsigned int i = 0u; i < 8u; ++i) {
            assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 480u, NULL) == noErr);
            time.mSampleTime += 480.0;
        }
        assert(!test.render_calls && !snag_audio_fault(owner));
        assert(ma_pcm_rb_available_write(&device->duplexRB.rb) == writable);
        assert(!device->coreaudio.captureSampleTimeValid);
        assert(!snag_audio_capture(owner, input, 480u, &position) && position == UINT32_MAX);
        ma_device__set_state(device, ma_device_state_started);
        /* A new source clock starts with the first live input callback. */
        time.mSampleTime = -480.25;
    }
    assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 480u, NULL) == noErr);
    pull(owner, output);
    if (!queued) assert(snag_audio_capture(owner, input, 480u, &position) == 480u);

    time.mSampleTime += mode == 1u ? 960.0 : mode == 2u ? 0.0 : 480.0;
    if (mode == 3u) {
        /* Missing timestamp metadata must not be interpreted as a clock jump. */
        time.mFlags = 0u;
        time.mSampleTime = -1000.0;
    }
    if (mode == 4u) {
        /* Exercise the real backend start, with only AudioUnitStart stubbed. */
        assert(ma_device_start__coreaudio(device) == MA_SUCCESS);
        time.mSampleTime = -1000.25;
    }
    bool loss = mode == 1u || mode == 2u;
    assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 960u, NULL) == noErr);
    pull(owner, output);
    fprintf(stderr, "CoreAudio clock: fixed=%d mode=%u queued=%d fault=%d\n",
        fixed, mode, queued, snag_audio_fault(owner));
    if (loss) {
        assert(snag_audio_fault(owner) == SNAG_AUDIO_CAPTURE_LOST);
        assert(test.render_calls == 1u);
        position = UINT32_MAX;
        assert(!snag_audio_capture(owner, input, 480u, &position) && position == UINT32_MAX);
        /* A later read at the old expected position cannot restore source. */
        time.mSampleTime = 24480.25;
        assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 480u, NULL) == noErr);
        pull(owner, output);
        assert(test.render_calls == 2u && snag_audio_fault(owner) == SNAG_AUDIO_CAPTURE_LOST);
        assert(!snag_audio_capture(owner, input, 480u, &position) && position == UINT32_MAX);
    } else {
        assert(!snag_audio_fault(owner) && test.render_calls == 2u);
        pull(owner, output);
        for (unsigned int i = 0u; i < (queued ? 3u : 2u); ++i)
            assert(snag_audio_capture(owner, input, 480u, &position) == 480u);
        /* Variable callback sizes and a newly valid timestamp keep their own
         * timeline; a constant fractional origin is also valid. */
        time.mSampleTime = mode == 3u ? 50000.25 : time.mSampleTime + 960.0;
        time.mFlags = kAudioTimeStampSampleTimeValid;
        for (unsigned int i = 0u; i < 2u; ++i) {
            assert(ma_on_input__coreaudio(device, &flags, &time, 1u, 480u, NULL) == noErr);
            pull(owner, output);
            assert(!snag_audio_fault(owner));
            uint32_t next = UINT32_MAX;
            assert(snag_audio_capture(owner, input, 480u, &next) == 480u);
            assert(next == position + 480u);
            position = next;
            time.mSampleTime += 480.0;
        }
    }
    ma_free(device->coreaudio.pAudioBufferList, &owner->context.allocationCallbacks);
    ma_log_uninit(&owner->context.log);
    release_backend(owner);
}
#endif /* MA_HAS_COREAUDIO */

static struct snag_audio_device *
backend_rate(unsigned int rate, bool fixed)
{
    struct snag_audio_device *owner = backend(fixed, 1u, ma_format_s16);
    ma_device *d = &owner->device;
    assert(ma_duplex_rb_uninit(&d->duplexRB) == MA_SUCCESS);
    owner->context.allocationCallbacks = ma_allocation_callbacks_init_default();
    d->capture.internalSampleRate = d->playback.internalSampleRate = rate;
    d->capture.internalPeriodSizeInFrames = d->playback.internalPeriodSizeInFrames = rate / 50u;
    ma_device_config defaults = ma_device_config_init(ma_device_type_duplex);
    d->resampling.algorithm = defaults.resampling.algorithm;
    d->resampling.linear.lpfOrder = defaults.resampling.linear.lpfOrder;
    d->resampling.pBackendVTable = defaults.resampling.pBackendVTable;
    d->resampling.pBackendUserData = defaults.resampling.pBackendUserData;
    /* Use the actual post-init converter/cache allocation, with no device I/O. */
    assert(ma_device__post_init_setup(d, ma_device_type_duplex) == MA_SUCCESS);
    assert(ma_duplex_rb_init(ma_format_s16, 1u, 24000u, rate, rate / 50u, NULL,
               &d->duplexRB) == MA_SUCCESS);
    ma_device__capture_counters_init(d);
    return owner;
}

static void
cache_units(void)
{
    const unsigned int rates[] = {12000u, 24000u, 44100u, 48000u, 96000u};
    for (size_t i = 0u; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        struct snag_audio_device *owner = backend_rate(rates[i], true);
        ma_uint64 expected = ma_calculate_frame_count_after_resampling(
            24000u, rates[i], rates[i] / 50u);
        fprintf(stderr, "playback cache: rate=%u client=%llu expected=%llu\n", rates[i],
            (unsigned long long)owner->device.playback.inputCacheCap,
            (unsigned long long)expected);
        assert(owner->device.playback.inputCacheCap == expected);
        release_backend(owner);
    }
}

struct cache_trace {
    int16_t samples[32768];
    size_t count;
};
static struct cache_trace *cache_trace;

static void
cache_callback(ma_device *d, void *out, const void *in, ma_uint32 frames)
{
    callback(d, out, in, frames);
    assert(cache_trace->count + frames <= 32768u);
    memcpy(cache_trace->samples + cache_trace->count, out, frames * sizeof(int16_t));
    cache_trace->count += frames;
}

static void
cache_pause(unsigned int rate, unsigned int pause_at)
{
    struct snag_audio_device *owner = backend_rate(rate, true);
    ma_device *d = &owner->device;
    struct cache_trace trace = {0};
    cache_trace = &trace;
    d->onData = cache_callback;
    int16_t source[12000], input[1920] = {0}, actual[115200], expected[115200];
    for (size_t i = 0u; i < 12000u; ++i) source[i] = (int16_t)(1000u + i);
    assert(snag_audio_play(owner, source, 12000u) == 12000u);
    snag_audio_finish(owner);
    unsigned int period = rate / 50u;
    uint32_t paused_cursor = 0u;
    for (unsigned int cycle = 0u; cycle < 60u; ++cycle) {
        if (cycle == pause_at) {
            ma_uint64 cached = d->playback.inputCacheRemaining +
                d->playback.intermediaryBufferLen;
            ma_uint64 budget = ma_calculate_frame_count_after_resampling(24000u, rate, period) +
                d->playback.intermediaryBufferCap;
            fprintf(stderr, "pause cache: rate=%u cycle=%u cached=%llu period+fixed=%llu\n",
                rate, cycle, (unsigned long long)cached, (unsigned long long)budget);
            /* One converted device period plus the existing fixed callback cache. */
            assert(cached <= budget);
            assert(!snag_audio_pause(owner, true, &paused_cursor));
        }
        if (cycle == pause_at + 6u) assert(!snag_audio_pause(owner, false, NULL));
        assert(ma_device_handle_backend_data_callback(d, NULL, input, period) == MA_SUCCESS);
        assert(ma_device_handle_backend_data_callback(d, actual + cycle * period, NULL,
                   period) == MA_SUCCESS);
        if (cycle >= pause_at && cycle < pause_at + 6u)
            assert(snag_audio_delivered(owner) == paused_cursor);
        int16_t captured[480];
        while (snag_audio_capture(owner, captured, 480u, NULL)) {}
        assert(!snag_audio_fault(owner));
    }
    assert(snag_audio_delivered(owner) == 12000u && !snag_audio_pending(owner));
    /* Compare every backend frame against the actual callback stream, including
     * pause silence and the resumed tail, through an independent converter. */
    ma_data_converter reference;
    ma_data_converter_config config = ma_data_converter_config_init(
        ma_format_s16, ma_format_s16, 1u, 1u, 24000u, rate);
    /* A device defaults to a different low-pass order than a bare converter. */
    config.resampling.algorithm = d->resampling.algorithm;
    config.resampling.linear.lpfOrder = d->resampling.linear.lpfOrder;
    config.resampling.pBackendVTable = d->resampling.pBackendVTable;
    config.resampling.pBackendUserData = d->resampling.pBackendUserData;
    assert(ma_data_converter_init(&config, NULL, &reference) == MA_SUCCESS);
    ma_uint64 in = trace.count, out = 60u * period;
    assert(ma_data_converter_process_pcm_frames(&reference, trace.samples, &in, expected,
               &out) == MA_SUCCESS);
    assert(out == 60u * period && !memcmp(actual, expected, (size_t)out * sizeof(int16_t)));
    ma_data_converter_uninit(&reference, NULL);
    cache_trace = NULL;
    release_backend(owner);
}

struct capture_trace {
    int16_t samples[16384];
    uint32_t count, next;
};

static void
capture_collect(struct snag_audio_device *owner, struct capture_trace *trace)
{
    int16_t samples[2048];
    uint32_t position, count;
    while ((count = snag_audio_capture(owner, samples, 2048u, &position))) {
        assert(trace->count + count <= 16384u);
        if (trace->count) assert(position == trace->next);
        memcpy(trace->samples + trace->count, samples, count * sizeof(*samples));
        trace->count += count;
        trace->next = position + count;
    }
}

static void
capture_boundary_run(unsigned int rate, bool fixed, bool split, bool private_input,
    bool fresh, struct capture_trace *trace)
{
    struct snag_audio_device *owner = backend_rate(rate, fixed);
    ma_device *d = &owner->device;
    owner->device_ready = true;
    unsigned int period = rate / 50u;
    int16_t zero[1920] = {0}, private_marker[1920], fresh_marker[1920], out[1920];
    for (unsigned int i = 0u; i < 1920u; ++i) {
        private_marker[i] = 1777;
        fresh_marker[i] = -2222;
    }
    assert(snag_audio_mute(owner, true) == 0);
    for (unsigned int i = 0u; i < 6u; ++i) {
        const int16_t *input = i >= 4u && private_input ? private_marker : zero;
        assert(ma_device_handle_backend_data_callback(d, NULL, input, period) == MA_SUCCESS);
        assert(ma_device_handle_backend_data_callback(d, out, NULL, period) == MA_SUCCESS);
    }
    if (split) {
        const int16_t *input = private_input ? private_marker : zero;
        assert(ma_device_handle_backend_data_callback(d, NULL, input, 73u) == MA_SUCCESS);
        assert(ma_device_handle_backend_data_callback(d, out, NULL, 73u) == MA_SUCCESS);
    }
    capture_collect(owner, trace);
    assert(!trace->count);
    assert(snag_audio_mute(owner, false) == 0);
    /* No new capture has acknowledged the reset yet. Playback still runs. */
    assert(ma_device_handle_backend_data_callback(d, out, NULL, period) == MA_SUCCESS);
    capture_collect(owner, trace);
    assert(!trace->count);
    assert(ma_device_handle_backend_data_callback(d, NULL, zero, period) == MA_SUCCESS);
    for (unsigned int i = 0u; i < 24u; ++i) {
        assert(ma_device_handle_backend_data_callback(d, out, NULL, period) == MA_SUCCESS);
        capture_collect(owner, trace);
        const int16_t *input = fresh && i < 2u ? fresh_marker : zero;
        assert(ma_device_handle_backend_data_callback(d, NULL, input, period) == MA_SUCCESS);
    }
    assert(!snag_audio_fault(owner) && trace->count);
    release_backend(owner);
}

static void
capture_boundaries(void)
{
    const unsigned int rates[] = {12000u, 24000u, 44100u, 48000u, 96000u};
    for (size_t i = 0u; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        for (unsigned int fixed = 0u; fixed < 2u; ++fixed) {
            for (unsigned int split = 0u; split < 2u; ++split) {
                struct capture_trace old = {0}, fresh = {0}, both = {0};
                capture_boundary_run(rates[i], fixed, split, true, false, &old);
                for (uint32_t j = 0u; j < old.count; ++j) assert(old.samples[j] == 0);
                capture_boundary_run(rates[i], fixed, split, false, true, &fresh);
                capture_boundary_run(rates[i], fixed, split, true, true, &both);
                assert(fresh.count == both.count && fresh.next == both.next);
                assert(!memcmp(fresh.samples, both.samples, fresh.count * sizeof(int16_t)));
                unsigned int nonzero = 0u;
                for (uint32_t j = 0u; j < fresh.count; ++j)
                    if (fresh.samples[j]) ++nonzero;
                assert(nonzero >= 950u);
            }
        }
    }
}

struct capture_race {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    bool entered, release;
    ma_resampling_backend *backend;
    ma_device *device;
};
static struct capture_race *capture_race;

static ma_result
capture_process(void *user, ma_resampling_backend *backend, const void *input,
    ma_uint64 *in_count, void *output, ma_uint64 *out_count)
{
    struct capture_race *race = capture_race;
    if (backend == race->backend) {
        pthread_mutex_lock(&race->lock);
        if (!race->entered) {
            race->entered = true;
            pthread_cond_broadcast(&race->changed);
            while (!race->release) pthread_cond_wait(&race->changed, &race->lock);
        }
        pthread_mutex_unlock(&race->lock);
    }
    return ma_resampling_backend_process__linear(user, backend, input, in_count, output,
        out_count);
}

static void *
capture_racing_producer(void *opaque)
{
    struct capture_race *race = opaque;
    int16_t private_marker[882];
    for (unsigned int i = 0u; i < 882u; ++i) private_marker[i] = 1777;
    assert(ma_device_handle_backend_data_callback(race->device, NULL, private_marker, 882u) ==
        MA_SUCCESS);
    return NULL;
}

static void
capture_inflight(void)
{
    struct snag_audio_device *owner = backend_rate(44100u, true);
    ma_device *d = &owner->device;
    owner->device_ready = true;
    int16_t zero[882] = {0}, out[882];
    assert(snag_audio_mute(owner, true) == 0);
    for (unsigned int i = 0u; i < 4u; ++i) {
        assert(ma_device_handle_backend_data_callback(d, NULL, zero, 882u) == MA_SUCCESS);
        assert(ma_device_handle_backend_data_callback(d, out, NULL, 882u) == MA_SUCCESS);
    }
    struct capture_race race = {.backend = d->capture.converter.resampler.pBackend,
        .device = d};
    assert(pthread_mutex_init(&race.lock, NULL) == 0);
    assert(pthread_cond_init(&race.changed, NULL) == 0);
    capture_race = &race;
    g_ma_linear_resampler_vtable.onProcess = capture_process;
    pthread_t producer;
    assert(pthread_create(&producer, NULL, capture_racing_producer, &race) == 0);
    pthread_mutex_lock(&race.lock);
    while (!race.entered) pthread_cond_wait(&race.changed, &race.lock);
    pthread_mutex_unlock(&race.lock);
    assert(snag_audio_mute(owner, false) == 0);
    struct capture_trace trace = {0};
    assert(ma_device_handle_backend_data_callback(d, out, NULL, 882u) == MA_SUCCESS);
    capture_collect(owner, &trace);
    assert(!trace.count);
    pthread_mutex_lock(&race.lock);
    race.release = true;
    pthread_cond_broadcast(&race.changed);
    pthread_mutex_unlock(&race.lock);
    assert(pthread_join(producer, NULL) == 0);
    g_ma_linear_resampler_vtable.onProcess = ma_resampling_backend_process__linear;
    /* The old in-flight producer must not acknowledge the later request. */
    ma_uint64 boundary;
    assert(ma_device_capture_boundary(d, atomic_load(&owner->mute) - 1u, &boundary) == MA_BUSY);
    for (unsigned int i = 0u; i < 12u; ++i) {
        assert(ma_device_handle_backend_data_callback(d, out, NULL, 882u) == MA_SUCCESS);
        capture_collect(owner, &trace);
        assert(ma_device_handle_backend_data_callback(d, NULL, zero, 882u) == MA_SUCCESS);
    }
    assert(trace.count && !snag_audio_fault(owner));
    for (uint32_t i = 0u; i < trace.count; ++i) assert(!trace.samples[i]);
    pthread_cond_destroy(&race.changed);
    pthread_mutex_destroy(&race.lock);
    capture_race = NULL;
    release_backend(owner);
}

static void
capture_repeated_mute(void)
{
    struct snag_audio_device *owner = backend_rate(24000u, true);
    ma_device *d = &owner->device;
    owner->device_ready = true;
    int16_t source[9600], private_marker[480], zero[480] = {0}, out[30720];
    for (unsigned int i = 0u; i < 9600u; ++i) source[i] = (int16_t)(1000u + i);
    for (unsigned int i = 0u; i < 480u; ++i) private_marker[i] = 1777;
    assert(snag_audio_play(owner, source, 9600u) == 9600u);
    snag_audio_finish(owner);
    unsigned int written = 0u;
    for (unsigned int cycle = 0u; cycle < 4u; ++cycle) {
        assert(snag_audio_mute(owner, true) == 0);
        if (cycle == 2u) atomic_store(&owner->mute, UINT32_MAX);
        for (unsigned int i = 0u; i < 4u; ++i) {
            assert(ma_device_handle_backend_data_callback(d, NULL, private_marker, 480u) ==
                MA_SUCCESS);
            assert(ma_device_handle_backend_data_callback(d, out + written, NULL, 480u) ==
                MA_SUCCESS);
            written += 480u;
        }
        assert(snag_audio_mute(owner, false) == 0);
        struct capture_trace trace = {0};
        for (unsigned int i = 0u; i < 12u; ++i) {
            assert(ma_device_handle_backend_data_callback(d, NULL, zero, 480u) == MA_SUCCESS);
            assert(ma_device_handle_backend_data_callback(d, out + written, NULL, 480u) ==
                MA_SUCCESS);
            written += 480u;
            capture_collect(owner, &trace);
        }
        assert(trace.count);
        for (uint32_t i = 0u; i < trace.count; ++i) assert(!trace.samples[i]);
    }
    unsigned int start = 0u;
    while (start < written && !out[start]) ++start;
    assert(start + 9600u <= written);
    assert(!memcmp(out + start, source, sizeof(source)));
    for (unsigned int i = start + 9600u; i < written; ++i) assert(!out[i]);
    assert(snag_audio_delivered(owner) == 9600u && !snag_audio_fault(owner));
    release_backend(owner);
}

static void
capture_converter_phase(void)
{
    ma_data_converter actual, reference;
    ma_data_converter_config config = ma_data_converter_config_init(
        ma_format_s16, ma_format_s16, 1u, 1u, 44100u, 24000u);
    assert(ma_data_converter_init(&config, NULL, &actual) == MA_SUCCESS);
    assert(ma_data_converter_init(&config, NULL, &reference) == MA_SUCCESS);
    int16_t marker[97], zero[97] = {0}, a[128], b[128];
    for (unsigned int i = 0u; i < 97u; ++i) marker[i] = 1777;
    for (unsigned int i = 0u; i < 40u; ++i) {
        if (i == 13u) {
            ma_linear_resampler *linear = &actual.resampler.state.linear;
            ma_uint32 integer = linear->inTimeInt, fraction = linear->inTimeFrac;
            assert(fraction);
            assert(ma_data_converter_clear_cache(&actual) == MA_SUCCESS);
            assert(integer == linear->inTimeInt && fraction == linear->inTimeFrac);
        }
        ma_uint64 in_a = 97u, in_b = 97u, out_a = 128u, out_b = 128u;
        assert(ma_data_converter_process_pcm_frames(&actual, i < 13u ? marker : zero,
                   &in_a, a, &out_a) == MA_SUCCESS);
        assert(ma_data_converter_process_pcm_frames(&reference, zero, &in_b, b, &out_b) ==
            MA_SUCCESS);
        assert(in_a == in_b && out_a == out_b);
        if (i >= 13u) assert(!memcmp(a, b, (size_t)out_a * sizeof(*a)));
    }
    ma_data_converter_uninit(&actual, NULL);
    ma_data_converter_uninit(&reference, NULL);
}

static void
capture_only(bool private_input, struct capture_trace *trace)
{
    struct snag_audio_device *owner = audio_buffers(true, false, 1u);
    assert(owner);
    ma_device *d = &owner->device;
    d->pUserData = owner;
    d->pContext = &owner->context;
    d->type = ma_device_type_capture;
    d->state.value = ma_device_state_started;
    d->onData = callback;
    d->onNotification = notification;
    d->sampleRate = 24000u;
    d->capture.format = ma_format_s16;
    d->capture.internalFormat = ma_format_f32;
    d->capture.channels = d->capture.internalChannels = 1u;
    d->capture.internalSampleRate = 48000u;
    d->capture.intermediaryBufferCap = d->capture.intermediaryBufferLen = 480u;
    d->capture.pIntermediaryBuffer = calloc(480u, sizeof(int16_t));
    assert(d->capture.pIntermediaryBuffer);
    assert(ma_device_set_master_volume(d, 1.0f) == MA_SUCCESS);
    ma_data_converter_config config = ma_data_converter_config_init(
        ma_format_f32, ma_format_s16, 1u, 1u, 48000u, 24000u);
    assert(ma_data_converter_init(&config, NULL, &d->capture.converter) == MA_SUCCESS);
    ma_device__capture_counters_init(d);
    owner->device_ready = true;
    assert(snag_audio_mute(owner, true) == 0);
    float input[960];
    for (unsigned int i = 0u; i < 16u; ++i) {
        if (i == 4u) assert(snag_audio_mute(owner, false) == 0);
        float sample = i < 4u ? (private_input ? 0.1f : 0.0f) : i < 6u ? -0.2f : 0.0f;
        for (unsigned int j = 0u; j < 960u; ++j) input[j] = sample;
        assert(ma_device_handle_backend_data_callback(d, NULL, input, 960u) == MA_SUCCESS);
        capture_collect(owner, trace);
    }
    assert(trace->count && !snag_audio_fault(owner));
    ma_data_converter_uninit(&d->capture.converter, NULL);
    free(d->capture.pIntermediaryBuffer);
    owner->device_ready = false;
    snag_audio_close(owner);
}

static struct {
    bool private_input;
    unsigned int reads;
    struct capture_trace *trace;
} blocking_capture;

static ma_result
capture_read(ma_device *d, void *frames, ma_uint32 count, ma_uint32 *read)
{
    *read = 0u;
    if (blocking_capture.reads == 16u) return MA_AT_END;
    struct snag_audio_device *owner = d->pUserData;
    if (blocking_capture.reads == 4u) assert(snag_audio_mute(owner, false) == 0);
    int16_t sample = blocking_capture.reads < 4u ?
        (blocking_capture.private_input ? 1777 : 0) : blocking_capture.reads < 6u ? -2222 : 0;
    int16_t *input = frames;
    for (ma_uint32 i = 0u; i < count; ++i) input[i] = sample;
    ++blocking_capture.reads;
    *read = count;
    return MA_SUCCESS;
}

static ma_result
capture_write(ma_device *d, const void *frames, ma_uint32 count, ma_uint32 *written)
{
    (void)frames;
    capture_collect(d->pUserData, blocking_capture.trace);
    if (written) *written = count;
    return MA_SUCCESS;
}

static void
capture_blocking(bool private_input, struct capture_trace *trace)
{
    struct snag_audio_device *owner = backend_rate(48000u, true);
    owner->device_ready = true;
    /* The blocking backend does not consume asynchronous duplex-ring padding. */
    owner->device.capture.producedFrames = owner->device.capture.intermediaryBufferLen;
    owner->context.callbacks.onDeviceRead = capture_read;
    owner->context.callbacks.onDeviceWrite = capture_write;
    blocking_capture.private_input = private_input;
    blocking_capture.reads = 0u;
    blocking_capture.trace = trace;
    assert(snag_audio_mute(owner, true) == 0);
    assert(ma_device_audio_thread__default_read_write(&owner->device) == MA_AT_END);
    assert(trace->count && !snag_audio_fault(owner));
    release_backend(owner);
}

static void
capture_other_backends(void)
{
    for (unsigned int blocking = 0u; blocking < 2u; ++blocking) {
        struct capture_trace fresh = {0}, both = {0};
        void (*run)(bool, struct capture_trace *) = blocking ? capture_blocking : capture_only;
        run(false, &fresh);
        run(true, &both);
        assert(fresh.count == both.count && fresh.next == both.next);
        assert(!memcmp(fresh.samples, both.samples, fresh.count * sizeof(int16_t)));
        unsigned int nonzero = 0u;
        for (uint32_t i = 0u; i < fresh.count; ++i)
            if (fresh.samples[i]) ++nonzero;
        assert(nonzero >= 950u);
    }
}

#ifdef MA_HAS_ALSA
static struct {
    ma_device *device;
    const char *mode;
    unsigned int polls;
    unsigned int reads;
    unsigned int recovers;
    unsigned int starts;
    unsigned int notices;
    int wakeup;
    bool playback;
} alsa_test;

static int
alsa_revents(ma_snd_pcm_t *pcm, struct pollfd *fds, unsigned int count,
    unsigned short *events)
{
    (void)pcm;
    (void)fds;
    assert(count == 1u);
    ++alsa_test.polls;
    *events = alsa_test.playback ? POLLOUT : POLLIN;
    if (!strcmp(alsa_test.mode, "wait-error")) return -EIO;
    if (!strcmp(alsa_test.mode, "wait-xrun-ready")) *events |= POLLERR;
    if (!strcmp(alsa_test.mode, "wait-xrun")) {
        *events = POLLERR;
        /* Bound the old consumer: its next poll receives an explicit stop.
         * The loss notification must already exist before that later wakeup. */
        uint64_t value = 1u;
        assert(write(alsa_test.wakeup, &value, sizeof(value)) == sizeof(value));
    }
    return 0;
}

static ma_snd_pcm_state_t
alsa_state(ma_snd_pcm_t *pcm)
{
    (void)pcm;
    return MA_SND_PCM_STATE_XRUN;
}

static ma_snd_pcm_sframes_t
alsa_read(ma_snd_pcm_t *pcm, void *output, ma_snd_pcm_uframes_t count)
{
    (void)pcm;
    ++alsa_test.reads;
    if (!strcmp(alsa_test.mode, "read-error")) {
        if (alsa_test.reads > 1u) {
            alsa_test.device->state.value = ma_device_state_stopped;
        }
        return -EIO;
    }
    if (alsa_test.reads == 1u) {
        if (!strcmp(alsa_test.mode, "read-overrun")) return -EPIPE;
        if (!strcmp(alsa_test.mode, "again")) return -EAGAIN;
        if (!strcmp(alsa_test.mode, "intr")) return -EINTR;
        if (!strcmp(alsa_test.mode, "stop-again") || !strcmp(alsa_test.mode, "stop-intr")) {
            alsa_test.device->state.value = ma_device_state_stopped;
            return !strcmp(alsa_test.mode, "stop-again") ? -EAGAIN : -EINTR;
        }
    }
    ma_snd_pcm_uframes_t got = count < 7u ? count : 7u;
    for (ma_snd_pcm_uframes_t i = 0u; i < got; ++i) {
        ((int16_t *)output)[i] = (int16_t)(1234u + i);
    }
    return (ma_snd_pcm_sframes_t)got;
}

static ma_snd_pcm_sframes_t
alsa_write(ma_snd_pcm_t *pcm, const void *input, ma_snd_pcm_uframes_t count)
{
    (void)pcm;
    (void)input;
    ++alsa_test.reads;
    return alsa_test.reads == 1u ? -EPIPE : (ma_snd_pcm_sframes_t)count;
}

static int
alsa_recover(ma_snd_pcm_t *pcm, int error, int silent)
{
    (void)pcm;
    assert(error == -EPIPE && silent);
    ++alsa_test.recovers;
    return 0;
}

static int
alsa_start(ma_snd_pcm_t *pcm)
{
    (void)pcm;
    ++alsa_test.starts;
    return 0;
}

static void
alsa_notice(const ma_device_notification *event)
{
    if (event->type == ma_device_notification_type_capture_error) ++alsa_test.notices;
    notification(event);
}

static void
alsa_capture_case(const char *mode)
{
    memset(&alsa_test, 0, sizeof(alsa_test));
    struct snag_audio_device *owner = backend(false, 1u, ma_format_s16);
    ma_device *device = &owner->device;
    int wakeup = eventfd(0u, EFD_NONBLOCK | EFD_CLOEXEC);
    int data = eventfd(1u, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(wakeup >= 0 && data >= 0);
    struct pollfd descriptors[2] = {{wakeup, POLLIN, 0}, {data, POLLIN, 0}};
    alsa_test.device = device;
    alsa_test.mode = mode;
    alsa_test.wakeup = wakeup;
    alsa_test.playback = !strcmp(mode, "playback");
    device->onNotification = alsa_notice;
    device->alsa.pPollDescriptorsCapture = descriptors;
    device->alsa.pollDescriptorCountCapture = 1u;
    device->alsa.pPollDescriptorsPlayback = descriptors;
    device->alsa.pollDescriptorCountPlayback = 1u;
    device->alsa.pPCMCapture = (ma_ptr)&alsa_test;
    device->alsa.pPCMPlayback = (ma_ptr)device;
    owner->context.alsa.snd_pcm_poll_descriptors_revents = (ma_proc)alsa_revents;
    owner->context.alsa.snd_pcm_state = (ma_proc)alsa_state;
    owner->context.alsa.snd_pcm_readi = (ma_proc)alsa_read;
    owner->context.alsa.snd_pcm_writei = (ma_proc)alsa_write;
    owner->context.alsa.snd_pcm_recover = (ma_proc)alsa_recover;
    owner->context.alsa.snd_pcm_start = (ma_proc)alsa_start;
    /* Already-buffered source must become unavailable after a loss notification. */
    int16_t input[480] = {0};
    int16_t output[480] = {0};
    callback(device, output, input, 480u);
    assert(snag_pcm_available(&owner->input) > 0u);
    if (!strcmp(mode, "stop")) {
        uint64_t value = 1u;
        assert(write(wakeup, &value, sizeof(value)) == sizeof(value));
    }
    ma_uint32 frames = 999u;
    ma_result result = alsa_test.playback ?
        ma_device_write__alsa(device, input, 480u, &frames) :
        ma_device_read__alsa(device, output, 480u, &frames);
    int fault = snag_audio_fault(owner);
    uint32_t available = snag_audio_capture(owner, input, 480u, NULL);
    bool lost = !strcmp(mode, "read-overrun") || !strcmp(mode, "read-error") ||
        !strcmp(mode, "wait-xrun") || !strcmp(mode, "wait-xrun-ready") ||
        !strcmp(mode, "wait-error");
    bool good;
    if (lost) {
        good = result != MA_SUCCESS && frames == 0u && fault == SNAG_AUDIO_CAPTURE_LOST &&
            !available && alsa_test.notices == 1u && !alsa_test.recovers && !alsa_test.starts &&
            alsa_test.reads <= 1u;
    } else if (alsa_test.playback) {
        good = result == MA_SUCCESS && frames == 480u && !fault && !alsa_test.notices &&
            alsa_test.recovers == 1u && alsa_test.starts == 1u && alsa_test.reads == 2u;
    } else if (!strcmp(mode, "stop") || !strcmp(mode, "stop-again") ||
        !strcmp(mode, "stop-intr")) {
        good = result == MA_DEVICE_NOT_STARTED && frames == 0u && !fault && !alsa_test.notices &&
            alsa_test.reads == (!strcmp(mode, "stop") ? 0u : 1u);
    } else {
        good = result == MA_SUCCESS && frames == 7u && output[0] == 1234 && output[6] == 1240 &&
            !fault && !alsa_test.notices && !alsa_test.recovers && !alsa_test.starts &&
            alsa_test.reads == ((!strcmp(mode, "again") || !strcmp(mode, "intr")) ? 2u : 1u);
    }
    printf("%s result=%d frames=%u fault=%d available=%u polls=%u reads=%u "
        "recover=%u start=%u notices=%u passed=%d\n", mode, result, frames, fault, available,
        alsa_test.polls, alsa_test.reads, alsa_test.recovers, alsa_test.starts,
        alsa_test.notices, good);
    assert(close(wakeup) == 0 && close(data) == 0);
    release_backend(owner);
    assert(good);
}

static void
alsa_capture_failures(void)
{
    const char *cases[] = {"short", "again", "intr", "stop", "stop-again", "stop-intr",
        "playback", "read-overrun", "read-error", "wait-xrun", "wait-xrun-ready", "wait-error"};
    for (size_t i = 0u; i < sizeof(cases) / sizeof(*cases); ++i) {
        alsa_capture_case(cases[i]);
    }
}
#endif /* MA_HAS_ALSA */

#endif /* SNAJPAGENT_AUDIO_DEVICE */

int
main(int argc, char **argv)
{
    assert(argc == 1 || (argc == 2 &&
        (!strcmp(argv[1], "cache-sizing") || !strcmp(argv[1], "cache-pause") ||
            !strcmp(argv[1], "coreaudio-capture") || !strcmp(argv[1], "coreaudio-clock") ||
            !strcmp(argv[1], "capture-boundary") || !strcmp(argv[1], "alsa-capture") ||
            !strcmp(argv[1], "echo-residual") || !strcmp(argv[1], "capture-clock") ||
            !strcmp(argv[1], "reference-partition"))));
#if SNAJPAGENT_AUDIO_DEVICE
    if (argc == 1 || !strcmp(argv[1], "reference-partition")) {
        reference_partition(1u);
        reference_partition(2u);
        reference_muted_tail();
        reference_pending_capture();
        puts("test_audio_backend: reference partition: ok");
        if (argc == 2) return 0;
    }
    if (argc == 1 || !strcmp(argv[1], "capture-clock")) {
        capture_clock_snapshot();
        puts("test_audio_backend: capture clock snapshot: ok");
        if (argc == 2) return 0;
    }
    if (argc == 1 || !strcmp(argv[1], "echo-residual")) {
        residual_echo_reference();
        puts("test_audio_backend: residual echo reference: ok");
        if (argc == 2) return 0;
    }
    if (argc == 1 || !strcmp(argv[1], "alsa-capture")) {
#ifdef MA_HAS_ALSA
        alsa_capture_failures();
        puts("test_audio_backend: ALSA capture failures: ok");
#else
        puts("test_audio_backend: ALSA capture: skipped (backend unavailable)");
#endif
        if (argc == 2) return 0;
    }
    if (argc == 1 || !strcmp(argv[1], "capture-boundary")) {
        capture_boundaries();
        capture_inflight();
        capture_repeated_mute();
        capture_converter_phase();
        capture_other_backends();
        puts("test_audio_backend: capture boundary: ok");
        if (argc == 2) return 0;
    }
    if (argc == 1 || !strcmp(argv[1], "coreaudio-capture")) {
#ifdef MA_HAS_COREAUDIO
        for (unsigned int fixed = 0u; fixed < 2u; ++fixed) {
            coreaudio_capture(fixed != 0u, 0u, false);
            for (unsigned int mode = 1u; mode <= 2u; ++mode)
                for (unsigned int queued = 0u; queued < 2u; ++queued)
                    coreaudio_capture(fixed != 0u, mode, queued != 0u);
        }
        puts("test_audio_backend: CoreAudio capture failures: ok");
#else
        puts("test_audio_backend: CoreAudio capture: skipped (backend unavailable)");
#endif
    }
    if (argc == 1 || !strcmp(argv[1], "coreaudio-clock")) {
#ifdef MA_HAS_COREAUDIO
        for (unsigned int fixed = 0u; fixed < 2u; ++fixed)
            for (unsigned int mode = 0u; mode < 6u; ++mode)
                for (unsigned int queued = 0u; queued < 2u; ++queued)
                    coreaudio_clock(fixed != 0u, mode, queued != 0u);
        puts("test_audio_backend: CoreAudio capture clock: ok");
#else
        puts("test_audio_backend: CoreAudio capture clock: skipped (backend unavailable)");
#endif
    }
    if (argc == 1 || !strcmp(argv[1], "cache-sizing")) cache_units();
    if (argc == 1 || !strcmp(argv[1], "cache-pause")) {
        const unsigned int rates[] = {24000u, 48000u, 96000u};
        const unsigned int pauses[] = {1u, 3u, 7u};
        for (size_t i = 0u; i < sizeof(rates) / sizeof(rates[0]); ++i)
            for (size_t j = 0u; j < sizeof(pauses) / sizeof(pauses[0]); ++j)
                cache_pause(rates[i], pauses[j]);
    }
    if (argc == 2) return 0;
    unsigned int available[] = {0u, 128u, 480u};
    for (unsigned int fixed = 0u; fixed < 2u; ++fixed)
        for (unsigned int channels = 1u; channels <= 2u; ++channels)
            for (size_t i = 0u; i < sizeof(available) / sizeof(*available); ++i)
                underrun(fixed != 0u, channels, available[i]);
    converted_tail(ma_format_f32);
    converted_tail(ma_format_u8);
    capture_overrun(false);
    capture_overrun(true);
    puts("test_audio_backend: ok (underrun, capture failure, rate conversion, "
         "cached pause/resume)");
#else
    puts("test_audio_backend: skipped (device support disabled)");
#endif
    return 0;
}
