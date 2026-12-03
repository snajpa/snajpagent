/* SPDX-License-Identifier: GPL-2.0-only */
/* Enter the real blocking worker without initializing a context or device. */
#if SNAJPAGENT_AUDIO_DEVICE
#ifndef MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#endif
#include "../src/miniaudio.c"
#endif /* SNAJPAGENT_AUDIO_DEVICE */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#if SNAJPAGENT_AUDIO_DEVICE
struct fixture {
    unsigned int reads, calls, writes, frames, generated;
    float output[8192];
    ma_int16 input[4096];
};

static ma_result
capture(ma_device *device, void *frames, ma_uint32 count, ma_uint32 *read)
{
    struct fixture *f = device->pUserData;
    if (f->reads++) return MA_AT_END;
    memset(frames, 0, count * sizeof(float));
    *read = count;
    return MA_SUCCESS;
}

static ma_result
render(ma_device *device, const void *frames, ma_uint32 count, ma_uint32 *written)
{
    struct fixture *f = device->pUserData;
    assert((f->frames + count) * 2u <= 8192u);
    memcpy(f->output + f->frames * 2u, frames, count * 2u * sizeof(float));
    f->frames += count;
    ++f->writes;
    if (written) *written = count;
    return MA_SUCCESS;
}

static void
client(ma_device *device, void *output, const void *input, ma_uint32 count)
{
    struct fixture *f = device->pUserData;
    assert(input && output && f->generated + count <= 4096u);
    for (unsigned int i = 0u; i < count; ++i)
        ((ma_int16 *)output)[i] = (ma_int16)(1000u + (f->generated + i) * 10u);
    memcpy(f->input + f->generated, output, count * sizeof(ma_int16));
    f->generated += count;
    ++f->calls;
}

static void
ring_padding(void)
{
    const unsigned int rates[] = {12000u, 24000u, 44100u, 48000u, 96000u};
    for (size_t i = 0u; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        ma_duplex_rb ring;
        assert(ma_duplex_rb_init(ma_format_s16, 1u, 24000u, rates[i], 480u, NULL,
                   &ring) == MA_SUCCESS);
        ma_uint32 available = ma_pcm_rb_available_read(&ring.rb);
        ma_uint32 capacity = ma_pcm_rb_get_subbuffer_size(&ring.rb);
        ma_uint32 expected = (ma_uint32)ma_calculate_frame_count_after_resampling(
            24000u, rates[i], 960u);
        fprintf(stderr, "duplex padding: rate=%u available=%u capacity=%u expected=%u\n",
            rates[i], available, capacity, expected);
        assert(available == expected && available <= capacity);
        assert(ma_pcm_rb_available_write(&ring.rb) == capacity - available);
        assert(ma_duplex_rb_uninit(&ring) == MA_SUCCESS);
    }
}

static void
blocking_output(ma_uint32 rate, ma_bool32 fixed)
{
    ma_context context = {0};
    ma_device device = {0};
    struct fixture f = {0};
    device.pContext = &context;
    device.pUserData = &f;
    device.type = ma_device_type_duplex;
    device.noFixedSizedCallback = !fixed;
    device.sampleRate = 24000u;
    device.state.value = ma_device_state_started;
    device.onData = client;
    context.callbacks.onDeviceRead = capture;
    context.callbacks.onDeviceWrite = render;
    device.capture.format = device.playback.format = ma_format_s16;
    device.capture.channels = device.playback.channels = 1u;
    device.capture.internalFormat = device.playback.internalFormat = ma_format_f32;
    device.capture.internalChannels = 1u;
    device.playback.internalChannels = 2u;
    device.capture.internalSampleRate = 48000u;
    device.playback.internalSampleRate = rate;
    device.capture.internalPeriodSizeInFrames = device.playback.internalPeriodSizeInFrames = 960u;
    if (fixed) {
        /* Match ma_device_init's initial fixed-callback cache state. */
        device.capture.intermediaryBufferCap = device.capture.intermediaryBufferLen = 480u;
        device.playback.intermediaryBufferCap = 480u;
        device.capture.pIntermediaryBuffer = calloc(480u, sizeof(ma_int16));
        device.playback.pIntermediaryBuffer = calloc(480u, sizeof(ma_int16));
        assert(device.capture.pIntermediaryBuffer && device.playback.pIntermediaryBuffer);
    }
    assert(ma_device_set_master_volume(&device, 1.0f) == MA_SUCCESS);
    ma_data_converter_config config = ma_data_converter_config_init(
        ma_format_f32, ma_format_s16, 1u, 1u, 48000u, 24000u);
    assert(ma_data_converter_init(&config, NULL, &device.capture.converter) == MA_SUCCESS);
    config = ma_data_converter_config_init(ma_format_s16, ma_format_f32, 1u, 2u, 24000u, rate);
    assert(ma_data_converter_init(&config, NULL, &device.playback.converter) == MA_SUCCESS);
    assert(ma_device_audio_thread__default_read_write(&device) == MA_AT_END);
    assert(f.calls == (fixed ? 2u : 1u) && f.generated == (fixed ? 960u : 480u));
    if (fixed) {
        /* Fixed framing prefetches the next callback into its retained cache. */
        assert(device.playback.intermediaryBufferLen == 480u);
        assert(!memcmp(device.playback.pIntermediaryBuffer, f.input + 480u,
            480u * sizeof(ma_int16)));
    }
    assert(f.writes == (rate == 24000u ? 1u : rate == 48000u ? 2u : 4u));

    /* A roomy independent conversion preserves the whole emitted source. */
    ma_data_converter reference;
    assert(ma_data_converter_init(&config, NULL, &reference) == MA_SUCCESS);
    float expected[8192];
    ma_uint64 in = 480u;
    ma_uint64 out = 4096u;
    assert(ma_data_converter_process_pcm_frames(&reference, f.input, &in, expected,
               &out) == MA_SUCCESS);
    unsigned int differences = 0u;
    for (unsigned int i = 0u; i < f.frames * 2u && i < out * 2u; ++i)
        differences += expected[i] != f.output[i];
    fprintf(stderr, "duplex output: rate=%u fixed=%u writes=%u frames=%u differences=%u\n",
        rate, fixed, f.writes, f.frames, differences);
    assert(in == 480u && out == f.frames && !differences);
    ma_data_converter_uninit(&reference, NULL);
    ma_data_converter_uninit(&device.playback.converter, NULL);
    ma_data_converter_uninit(&device.capture.converter, NULL);
    free(device.capture.pIntermediaryBuffer);
    free(device.playback.pIntermediaryBuffer);
}
#endif /* SNAJPAGENT_AUDIO_DEVICE */

int
main(int argc, char **argv)
{
    assert(argc == 1 || (argc == 2 &&
        (!strcmp(argv[1], "ring") || !strcmp(argv[1], "playback"))));
#if SNAJPAGENT_AUDIO_DEVICE
    if (argc == 1 || !strcmp(argv[1], "ring")) ring_padding();
    if (argc == 1 || !strcmp(argv[1], "playback")) {
        const ma_uint32 rates[] = {24000u, 48000u, 96000u};
        for (size_t i = 0u; i < sizeof(rates) / sizeof(rates[0]); ++i) {
            blocking_output(rates[i], MA_FALSE);
            blocking_output(rates[i], MA_TRUE);
        }
    }
#else
    fprintf(stderr, "duplex resampling: skipped (device audio disabled)\n");
#endif /* SNAJPAGENT_AUDIO_DEVICE */
    return 0;
}
