/* SPDX-License-Identifier: GPL-2.0-only */
/* Public Speex API checks: no known path is supplied to the canceller. */
static void
test_echo_path_cold(void)
{
    enum { block = 480, delay = 1457, history_size = 8192 };
    int16_t history[history_size] = {0};
    int16_t reference[block];
    int16_t microphone[block];
    int16_t output[block];
    uint64_t began = snag_monotonic_ms();
    SpeexEchoState *echo = speex_echo_state_init(block, 6000);
    uint64_t initialized = snag_monotonic_ms() - began;
    int rate = 24000;
    assert(echo);
    fprintf(stderr, "cold echo initialization=%llu ms\n", (unsigned long long)initialized);
    /* A fresh process catches runtime FFT plan benchmarking. The measured
     * slow-CPU initialization is milliseconds; leave scheduling headroom. */
    assert(initialized < 1000u);
    assert(!speex_echo_ctl(echo, SPEEX_ECHO_SET_SAMPLING_RATE, &rate));
    uint32_t random = 0x9ea87461u;
    unsigned int at = 0u;
    double before = 0.0;
    double after = 0.0;
    for (int frame = 0; frame < 60; ++frame) {
        for (int i = 0; i < block; ++i) {
            random = random * 1664525u + 1013904223u;
            reference[i] = (int16_t)((int)(random >> 24u) - 128);
            microphone[i] = at >= delay ? history[(at - delay) % history_size] : 0;
            history[at % history_size] = reference[i];
            ++at;
        }
        speex_echo_cancellation(echo, microphone, reference, output);
        if (frame >= 10 && frame < 20) {
            for (int i = 0; i < block; ++i) {
                before += (double)microphone[i] * microphone[i];
                after += (double)output[i] * output[i];
            }
        }
    }
    speex_echo_state_destroy(echo);
    assert(before > 0.0);
    fprintf(stderr, "cold echo residual ratio=%.9f\n", after / before);
    /* Catch first-answer leakage, rather than only testing a warmed filter. */
    assert(after < before * 0.1);
}

static void
test_echo_path_disappears(void)
{
    enum { block = 480, delay = 1457, history_size = 8192 };
    int16_t history[history_size] = {0};
    int16_t reference[block];
    int16_t microphone[block];
    int16_t output[block];
    SpeexEchoState *echo = speex_echo_state_init(block, 6000);
    int rate = 24000;
    assert(echo && !speex_echo_ctl(echo, SPEEX_ECHO_SET_SAMPLING_RATE, &rate));
    uint32_t random = 0x9ea87461u;
    unsigned int at = 0u;
    double before = 0.0, residual = 0.0, added = 0.0;
    for (int frame = 0; frame < 180; ++frame) {
        bool path_exists = frame < 60 || frame >= 120;
        for (int i = 0; i < block; ++i) {
            random = random * 1664525u + 1013904223u;
            reference[i] = (int16_t)(((int)(random >> 16u) - 32768) / 4);
            microphone[i] = path_exists && at >= delay
                ? history[(at - delay) % history_size] / 2 : 0;
            history[at % history_size] = reference[i];
            ++at;
        }
        speex_echo_cancellation(echo, microphone, reference, output);
        if (frame >= 140) {
            for (int i = 0; i < block; ++i) {
                before += (double)microphone[i] * microphone[i];
                residual += (double)output[i] * output[i];
            }
        } else if (frame >= 70 && frame < 120) {
            for (int i = 0; i < block; ++i) added += (double)output[i] * output[i];
        }
    }
    speex_echo_state_destroy(echo);
    fprintf(stderr, "missing echo added=%.9f restored residual ratio=%.9f\n",
        added, residual / before);
    /* No microphone signal follows removal. A learned path must not keep
     * subtracting a copy of the reference; later echo must still be acquired. */
    assert(added == 0.0 && before > 0.0 && residual < before * 0.1);
}

static void
test_echo_path_lifetime(int block, int rate, int tail)
{
    SpeexEchoState *separate = speex_echo_state_init(block, tail);
    SpeexEchoState *aliased = speex_echo_state_init(block, tail);
    assert(separate && aliased);
    assert(!speex_echo_ctl(separate, SPEEX_ECHO_SET_SAMPLING_RATE, &rate));
    assert(!speex_echo_ctl(aliased, SPEEX_ECHO_SET_SAMPLING_RATE, &rate));
    int16_t history[16384];
    int16_t microphone[480];
    int16_t inplace[480];
    int16_t reference[480];
    int16_t output[480];
    assert(block > 0 && block <= 480);
    for (int pass = 0; pass < 2; ++pass) {
        speex_echo_state_reset(separate);
        speex_echo_state_reset(aliased);
        memset(history, 0, sizeof(history));
        uint32_t random = 0x7461fbc9u;
        unsigned int at = 0u;
        unsigned int delay = (unsigned int)block * 3u + 17u;
        for (int frame = 0; frame < 100; ++frame) {
            for (int i = 0; i < block; ++i) {
                random = random * 1664525u + 1013904223u;
                reference[i] = (int16_t)(((int)(random >> 16u) - 32768) / 4);
                microphone[i] = at >= delay ? history[(at - delay) % 16384u] / 2 : 0;
                history[at % 16384u] = reference[i];
                ++at;
            }
            memcpy(inplace, microphone, (size_t)block * sizeof(*inplace));
            speex_echo_cancellation(separate, microphone, reference, output);
            speex_echo_cancellation(aliased, inplace, reference, inplace);
            assert(!memcmp(output, inplace, (size_t)block * sizeof(*output)));
        }
    }
    speex_echo_state_destroy(separate);
    speex_echo_state_destroy(aliased);
}
