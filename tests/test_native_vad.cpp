/* SPDX-License-Identifier: GPL-2.0-only */
#include <whisper.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "native_vad_reference.h"

static std::vector<float>
samples()
{
    std::vector<float> input(512u * 256u + 37u);
    uint32_t state = 0x5e21ad63u;
    const double pi = std::acos(-1.0);
    const int scales[] = {0, 30, 300, 3000};
    for (size_t i = 0; i < input.size(); ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        int noise = static_cast<int>(state & 65535u) - 32768;
        size_t block = i / 512u;
        double phase = 2.0 * pi * (120u + block % 13u * 31u) * i / 16000.0;
        double value = (0.4 * std::sin(phase) + 0.2 * std::sin(2.4 * phase) +
                        0.1 * noise / 32768.0) * scales[(block / 16u) % 4u];
        input[i] = static_cast<float>(std::lround(value)) / 32768.0f;
    }
    return input;
}

static bool
matches(float actual, size_t index, const char *mode)
{
    /* GGML stores convolution weights as half precision; the reference is F32. */
    if (std::isfinite(actual) && std::fabs(actual - reference[index]) <= 0.01f)
        return true;
    std::fprintf(stderr, "%s frame=%zu probability=%.9g reference=%.9g\n",
        mode, index, static_cast<double>(actual), static_cast<double>(reference[index]));
    return false;
}

static bool
check(struct whisper_vad_context *context, const std::vector<float> &input)
{
    const size_t frames = sizeof(reference) / sizeof(*reference);
    if ((input.size() + 511u) / 512u != frames ||
        !whisper_vad_detect_speech(context, input.data(), static_cast<int>(input.size())) ||
        whisper_vad_n_probs(context) != static_cast<int>(frames))
        return false;
    for (size_t i = 0; i < frames; ++i)
        if (!matches(whisper_vad_probs(context)[i], i, "batch")) return false;

    /* Reuse the same context and exercise its last partial window twice. */
    for (unsigned int attempt = 0; attempt < 2u; ++attempt) {
        /* End with nonzero waveform context before the explicit reset. */
        if (!whisper_vad_detect_speech(context, input.data(), 512 * 64)) return false;
        whisper_vad_reset_state(context);
        for (size_t i = 0; i < frames; ++i) {
            size_t offset = i * 512u;
            size_t count = input.size() - offset;
            if (count > 512u) count = 512u;
            if (!whisper_vad_detect_speech_no_reset(context, input.data() + offset,
                    static_cast<int>(count)) || whisper_vad_n_probs(context) != 1 ||
                !matches(whisper_vad_probs(context)[0], i, "stream"))
                return false;
        }
    }
    std::printf("VAD reference parity: %zu windows, batch/stream/reset/partial PASS\n", frames);
    return true;
}

static void
quiet(enum ggml_log_level level, const char *text, void *opaque)
{
    (void)level;
    (void)text;
    (void)opaque;
}

int
main(int argc, char **argv)
{
    if (argc != 2) return 2;
    whisper_log_set(quiet, nullptr);
    auto options = whisper_vad_default_context_params();
    options.use_gpu = false;
    options.n_threads = 4;
    auto *context = whisper_vad_init_from_file_with_params(argv[1], options);
    if (!context) return 1;
    bool passed = check(context, samples());
    whisper_vad_free(context);
    return passed ? 0 : 1;
}
