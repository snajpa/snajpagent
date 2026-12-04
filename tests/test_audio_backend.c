/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise real backend conversion, duplex buffering and the application
 * callback. No context or physical device is initialized or started. */
#if SNAJPAGENT_AUDIO_DEVICE
#include "../src/miniaudio.c"
#undef MINIAUDIO_IMPLEMENTATION
#endif
#include "../src/audio_device.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>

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
backend_rate(unsigned int rate)
{
    struct snag_audio_device *owner = backend(true, 1u, ma_format_s16);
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
    return owner;
}

static void
cache_units(void)
{
    const unsigned int rates[] = {12000u, 24000u, 44100u, 48000u, 96000u};
    for (size_t i = 0u; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        struct snag_audio_device *owner = backend_rate(rates[i]);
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
    struct snag_audio_device *owner = backend_rate(rate);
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
#endif /* SNAJPAGENT_AUDIO_DEVICE */

int
main(int argc, char **argv)
{
    assert(argc == 1 || (argc == 2 &&
        (!strcmp(argv[1], "cache-sizing") || !strcmp(argv[1], "cache-pause") ||
            !strcmp(argv[1], "coreaudio-capture") || !strcmp(argv[1], "coreaudio-clock"))));
#if SNAJPAGENT_AUDIO_DEVICE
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
            for (unsigned int mode = 0u; mode < 5u; ++mode)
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
