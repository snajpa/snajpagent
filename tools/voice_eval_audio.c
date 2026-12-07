/* SPDX-License-Identifier: GPL-2.0-only */
/* Link the real callback, DSP and rings, replacing only device lifecycle. */
#define snag_audio_open snag_voice_eval_hardware_open
#define snag_audio_close snag_voice_eval_buffers_close
#define snag_audio_close_recorded snag_voice_eval_buffers_close_recorded
#define snag_audio_devices snag_voice_eval_hardware_devices
#define snag_audio_capture snag_voice_eval_capture
#include "../src/audio_device.c"
#undef snag_audio_open
#undef snag_audio_close
#undef snag_audio_close_recorded
#undef snag_audio_devices
#undef snag_audio_capture

#include <stdio.h>
#if SNAJPAGENT_AUDIO_DEVICE
#include <pthread.h>

static struct {
    struct snag_audio_device *device;
    pthread_t thread;
    atomic_bool stop;
    bool started, inject_overrun, slow_capture, slow_after_output, echo_enabled;
    uint32_t input_frames;
    const char *overrun_path;
    FILE *input, *output, *uplink;
    FILE *microphone, *near;
    int16_t echo[3][480];
    size_t echo_index;
} replay;

static ma_result
replay_backend_init(ma_context *context, const ma_context_config *config,
    ma_backend_callbacks *callbacks)
{
    (void)context;
    *callbacks = config->custom;
    return MA_SUCCESS;
}

static ma_result
replay_device_init(ma_device *device, const ma_device_config *config,
    ma_device_descriptor *playback, ma_device_descriptor *capture)
{
    (void)device;
    (void)config;
    ma_device_descriptor *directions[] = {playback, capture};
    for (size_t i = 0u; i < 2u; ++i) {
        directions[i]->format = ma_format_s16;
        directions[i]->channels = 1u;
        directions[i]->sampleRate = 24000u;
        directions[i]->periodSizeInFrames = 480u;
        directions[i]->periodSizeInMilliseconds = 20u;
        directions[i]->periodCount = 2u;
        directions[i]->channelMap[0] = MA_CHANNEL_MONO;
    }
    return MA_SUCCESS;
}

static ma_result
replay_device_control(ma_device *device)
{
    (void)device;
    return MA_SUCCESS;
}

static int
replay_backend_open(struct snag_audio_device *owner)
{
    ma_backend backend = ma_backend_custom;
    ma_context_config context = ma_context_config_init();
    context.custom.onContextInit = replay_backend_init;
    context.custom.onDeviceInit = replay_device_init;
    context.custom.onDeviceStart = replay_device_control;
    context.custom.onDeviceStop = replay_device_control;
    if (ma_context_init(&backend, 1u, &context, &owner->context) != MA_SUCCESS) return -1;
    owner->context_ready = true;
    ma_device_config config = ma_device_config_init(ma_device_type_duplex);
    config.capture.format = config.playback.format = ma_format_s16;
    config.capture.channels = config.playback.channels = 1u;
    config.sampleRate = 24000u;
    config.periodSizeInMilliseconds = 20u;
    config.dataCallback = callback;
    config.notificationCallback = notification;
    config.pUserData = owner;
    if (ma_device_init(&owner->context, &config, &owner->device) != MA_SUCCESS) return -1;
    owner->device_ready = true;
    return ma_device_start(&owner->device) == MA_SUCCESS ? 0 : -1;
}

static void *
replay_audio(void *opaque)
{
    struct snag_audio_device *owner = opaque;
    uint64_t next = snag_monotonic_ms();
    while (!atomic_load(&replay.stop)) {
        uint64_t now = snag_monotonic_ms();
        if (now < next) {
            snag_sleep_ms((unsigned int)(next - now));
            continue;
        }
        int16_t input[480] = {0};
        int16_t output[480] = {0};
        if (!(atomic_load(&owner->mute) & 1u) &&
            fread(input, sizeof(*input), 480u, replay.input) < 480u && ferror(replay.input)) {
            atomic_store(&owner->fault, 1u);
            break;
        }
        if (!(atomic_load(&owner->mute) & 1u)) {
            replay.input_frames += 480u;
            if (replay.inject_overrun && replay.input_frames >= 12000u) {
                replay.inject_overrun = false;
                (void)snag_audio_fixture_capture_overrun(owner);
            }
        }
        if (replay.overrun_path) {
            FILE *trigger = fopen(replay.overrun_path, "r+");
            if (trigger) {
                int result = snag_audio_fixture_capture_overrun(owner);
                int written = fprintf(trigger, "%llu %d %d\n",
                    (unsigned long long)snag_monotonic_ms(),
                    snag_audio_fault(owner), result);
                int closed = fclose(trigger);
                replay.overrun_path = NULL;
                if (written < 0 || closed) break;
            }
        }
        if (replay.echo_enabled) {
            if (fwrite(input, sizeof(*input), 480u, replay.near) != 480u) {
                atomic_store(&owner->fault, SNAG_AUDIO_CAPTURE_LOST);
                break;
            }
            /* The fixture path is unknown to the actual DSP. Feedback follows
             * actual rendered output, including pauses and startup silence. */
            for (size_t i = 0u; i < 480u; ++i) {
                int value = input[i] + replay.echo[replay.echo_index][i] / 2;
                input[i] = (int16_t)(value < -32768 ? -32768 : value > 32767 ? 32767 : value);
            }
            if (fwrite(input, sizeof(*input), 480u, replay.microphone) != 480u) {
                atomic_store(&owner->fault, SNAG_AUDIO_CAPTURE_LOST);
                break;
            }
        }
        if (owner->device_ready) {
            if (ma_device_handle_backend_data_callback(&owner->device, NULL, input, 480u) !=
                    MA_SUCCESS ||
                ma_device_handle_backend_data_callback(&owner->device, output, NULL, 480u) !=
                    MA_SUCCESS) {
                atomic_store(&owner->fault, SNAG_AUDIO_CAPTURE_LOST);
                break;
            }
        } else {
            snag_audio_fixture_io(owner, output, input, 480u);
        }
        if (replay.echo_enabled) {
            memcpy(replay.echo[replay.echo_index], output, sizeof(output));
            replay.echo_index = (replay.echo_index + 1u) % 3u;
        }
        if (fwrite(output, sizeof(*output), 480u, replay.output) != 480u) {
            atomic_store(&owner->fault, 1u);
            break;
        }
        next += 20u;
    }
    return NULL;
}

void
snag_audio_close_recorded(struct snag_audio_device *owner, struct snag_audio_recording *summary)
{
    if (owner && owner == replay.device) {
        atomic_store(&replay.stop, true);
        if (replay.started) pthread_join(replay.thread, NULL);
        if (replay.input) fclose(replay.input);
        if (replay.output) fclose(replay.output);
        if (replay.uplink) fclose(replay.uplink);
        if (replay.microphone) fclose(replay.microphone);
        if (replay.near) fclose(replay.near);
        memset(&replay, 0, sizeof(replay));
    }
    snag_voice_eval_buffers_close_recorded(owner, summary);
}

static FILE *
replay_trace_open(const char *output, const char *suffix)
{
    size_t length = strlen(output) + strlen(suffix) + 1u;
    char *path = malloc(length);
    if (!path) return NULL;
    snprintf(path, length, "%s%s", output, suffix);
    FILE *file = fopen(path, "wbx");
    free(path);
    return file;
}

int
snag_audio_open(bool capture, bool playback, unsigned int channels, const char *input_name,
    const char *output_name, struct snag_audio_device **out, char *error, size_t size)
{
    (void)input_name;
    (void)output_name;
    *out = NULL;
    const char *input = getenv("SNAG_VOICE_EVAL_INPUT");
    const char *output = getenv("SNAG_VOICE_EVAL_OUTPUT");
    const char *uplink = getenv("SNAG_VOICE_EVAL_UPLINK");
    const char *enabled = getenv("SNAG_VOICE_EVAL_OWNER");
    const char *backend = getenv("SNAG_VOICE_EVAL_BACKEND");
    const char *echo = getenv("SNAG_VOICE_EVAL_ECHO");
    if (!enabled || strcmp(enabled, "allow-live") || !input || !output || !uplink ||
        !capture || !playback || channels != 1u || replay.device ||
        (backend && strcmp(backend, "1")) || (echo && strcmp(echo, "1"))) {
        snag_errorf(error, size,
            "Voice evaluation requires one explicit file-backed duplex device");
        return -1;
    }
    struct snag_audio_device *owner = snag_audio_fixture_duplex();
    if (!owner) return -1;
    replay.device = owner;
    replay.echo_enabled = echo != NULL;
    const char *overrun = getenv("SNAG_VOICE_EVAL_CAPTURE_OVERRUN");
    replay.inject_overrun = overrun && !strcmp(overrun, "1");
    const char *slow = getenv("SNAG_VOICE_EVAL_SLOW_CAPTURE");
    replay.slow_capture = slow && !strcmp(slow, "1");
    replay.slow_after_output = slow && !strcmp(slow, "after-output");
    replay.overrun_path = getenv("SNAG_VOICE_EVAL_CAPTURE_OVERRUN_FILE");
    atomic_init(&replay.stop, false);
    snag_audio_fixture_period(owner, 480u);
    if (backend && replay_backend_open(owner)) {
        snag_errorf(error, size, "Cannot initialize the file-backed evaluation backend");
        snag_audio_close_recorded(owner, NULL);
        return -1;
    }
    replay.input = fopen(input, "rb");
    replay.output = fopen(output, "wbx");
    replay.uplink = fopen(uplink, "wbx");
    if (replay.echo_enabled) {
        replay.microphone = replay_trace_open(output, ".microphone");
        replay.near = replay_trace_open(output, ".near");
    }
    if (!replay.input || !replay.output || !replay.uplink ||
        (replay.echo_enabled && (!replay.microphone || !replay.near)) ||
        pthread_create(&replay.thread, NULL, replay_audio, owner)) {
        snag_errorf(error, size, "Cannot open voice evaluation audio files or callback thread");
        snag_audio_close_recorded(owner, NULL);
        return -1;
    }
    replay.started = true;
    *out = owner;
    return 0;
}

uint32_t
snag_audio_capture(struct snag_audio_device *owner, int16_t *samples,
    uint32_t capacity, uint32_t *position)
{
    uint32_t count = snag_voice_eval_capture(owner, samples, capacity, position);
    /* A slow consumer keeps the real paced producer ahead without changing PCM. */
    if (owner == replay.device && count && (replay.slow_capture ||
        (replay.slow_after_output && snag_audio_delivered(owner)))) {
        snag_sleep_ms(30u);
    }
    if (owner == replay.device && count &&
        fwrite(samples, sizeof(*samples), count, replay.uplink) != count) {
        atomic_store(&owner->fault, 1u);
    }
    return count;
}
#else
void
snag_audio_close_recorded(struct snag_audio_device *owner, struct snag_audio_recording *summary)
{
    snag_voice_eval_buffers_close_recorded(owner, summary);
}

int
snag_audio_open(bool capture, bool playback, unsigned int channels, const char *input,
    const char *output, struct snag_audio_device **out, char *error, size_t size)
{
    (void)capture;
    (void)playback;
    (void)channels;
    (void)input;
    (void)output;
    *out = NULL;
    snag_errorf(error, size, "Voice evaluation requires WITH_AUDIO_DEVICE=1");
    return -1;
}

uint32_t
snag_audio_capture(struct snag_audio_device *owner, int16_t *samples,
    uint32_t capacity, uint32_t *position)
{
    return snag_voice_eval_capture(owner, samples, capacity, position);
}
#endif /* SNAJPAGENT_AUDIO_DEVICE */

void
snag_audio_close(struct snag_audio_device *owner)
{
    snag_audio_close_recorded(owner, NULL);
}

int
snag_audio_devices(struct snag_buf *out, char *error, size_t size)
{
    (void)out;
    snag_errorf(error, size, "Physical devices are unavailable in voice evaluation");
    return -1;
}
