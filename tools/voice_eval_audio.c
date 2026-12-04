/* SPDX-License-Identifier: GPL-2.0-only */
/* Link the real callback, DSP and rings, replacing only device lifecycle. */
#define snag_audio_open snag_voice_eval_hardware_open
#define snag_audio_close snag_voice_eval_buffers_close
#define snag_audio_devices snag_voice_eval_hardware_devices
#define snag_audio_capture snag_voice_eval_capture
#include "../src/audio_device.c"
#undef snag_audio_open
#undef snag_audio_close
#undef snag_audio_devices
#undef snag_audio_capture

#include <stdio.h>
#if SNAJPAGENT_AUDIO_DEVICE
#include <pthread.h>

static struct {
    struct snag_audio_device *device;
    pthread_t thread;
    atomic_bool stop;
    bool started, inject_overrun;
    uint32_t input_frames;
    const char *overrun_path;
    FILE *input, *output, *uplink;
} replay;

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
        snag_audio_fixture_io(owner, output, input, 480u);
        if (fwrite(output, sizeof(*output), 480u, replay.output) != 480u) {
            atomic_store(&owner->fault, 1u);
            break;
        }
        next += 20u;
    }
    return NULL;
}

void
snag_audio_close(struct snag_audio_device *owner)
{
    if (owner && owner == replay.device) {
        atomic_store(&replay.stop, true);
        if (replay.started) pthread_join(replay.thread, NULL);
        if (replay.input) fclose(replay.input);
        if (replay.output) fclose(replay.output);
        if (replay.uplink) fclose(replay.uplink);
        memset(&replay, 0, sizeof(replay));
    }
    snag_voice_eval_buffers_close(owner);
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
    if (!enabled || strcmp(enabled, "allow-live") || !input || !output || !uplink ||
        !capture || !playback || channels != 1u || replay.device) {
        snag_errorf(error, size,
            "Voice evaluation requires one explicit file-backed duplex device");
        return -1;
    }
    struct snag_audio_device *owner = snag_audio_fixture_duplex();
    if (!owner) return -1;
    replay.device = owner;
    const char *overrun = getenv("SNAG_VOICE_EVAL_CAPTURE_OVERRUN");
    replay.inject_overrun = overrun && !strcmp(overrun, "1");
    replay.overrun_path = getenv("SNAG_VOICE_EVAL_CAPTURE_OVERRUN_FILE");
    atomic_init(&replay.stop, false);
    snag_audio_fixture_period(owner, 480u);
    replay.input = fopen(input, "rb");
    replay.output = fopen(output, "wbx");
    replay.uplink = fopen(uplink, "wbx");
    if (!replay.input || !replay.output || !replay.uplink ||
        pthread_create(&replay.thread, NULL, replay_audio, owner)) {
        snag_errorf(error, size, "Cannot open voice evaluation audio files or callback thread");
        snag_audio_close(owner);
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
    if (owner == replay.device && count &&
        fwrite(samples, sizeof(*samples), count, replay.uplink) != count) {
        atomic_store(&owner->fault, 1u);
    }
    return count;
}
#else
void
snag_audio_close(struct snag_audio_device *owner)
{
    snag_voice_eval_buffers_close(owner);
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

int
snag_audio_devices(struct snag_buf *out, char *error, size_t size)
{
    (void)out;
    snag_errorf(error, size, "Physical devices are unavailable in voice evaluation");
    return -1;
}
