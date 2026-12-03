/* SPDX-License-Identifier: GPL-2.0-only */
#include <whisper.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

static double
reference_probability(struct whisper_context *context, int offset, const char *prompt)
{
    if (whisper_encode(context, offset, 4)) return -1;
    std::vector<whisper_token> tokens;
    if (prompt) {
        std::vector<whisper_token> prefix(256);
        int count = whisper_tokenize(context, prompt, prefix.data(), prefix.size());
        if (count < 0) return -1;
        tokens.push_back(whisper_token_prev(context));
        tokens.insert(tokens.end(), prefix.begin(), prefix.begin() + count);
    }
    tokens.push_back(whisper_token_sot(context));
    if (whisper_decode(context, tokens.data(), tokens.size(), 0, 4)) return -1;

    /* The public decoder returns the requested last-token row. Compute its
     * probability independently of full transcription's batched prompt path. */
    int vocabulary = whisper_n_vocab(context);
    const float *logits = whisper_get_logits(context) + vocabulary * (tokens.size() - 1u);
    float largest = *std::max_element(logits, logits + vocabulary);
    double sum = 0;
    for (int i = 0; i < vocabulary; ++i) sum += std::exp(double(logits[i] - largest));
    return std::exp(double(logits[whisper_token_nosp(context)] - largest)) / sum;
}

static bool
check_case(struct whisper_context *model, struct whisper_context *reference, unsigned int scenario)
{
    bool multiple_windows = scenario == 1u;
    std::vector<float> input((multiple_windows ? 35u : 2u) * 16000u, 0.0f);
    const char *prompt = scenario == 2u ? "These words are a synthetic decoder prefix." : nullptr;
    auto options = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    options.n_threads = 4;
    options.language = multiple_windows ? "auto" : "en";
    options.no_context = true;
    /* Decode each silent window independently, so its reference has no
     * inferred preceding text. The third case covers an explicit text prefix. */
    if (multiple_windows) options.n_max_text_ctx = 0;
    options.initial_prompt = prompt;
    /* Keep the same prefix throughout this contract test's decode attempt. */
    options.temperature_inc = 0;
    options.print_progress = options.print_realtime = false;
    options.print_timestamps = options.print_special = false;
    int status = whisper_full(model, options, input.data(), input.size());
    int segments = whisper_full_n_segments(model);
    if (status || !segments || whisper_pcm_to_mel(reference, input.data(), input.size(), 4)) {
        std::fprintf(stderr, "case=%u status=%d segments=%d: missing comparison\n",
            scenario, status, segments);
        return false;
    }

    bool passed = true;
    bool later_window = false;
    for (int i = 0; i < segments; ++i) {
        int offset = whisper_full_get_segment_t0(model, i) >= 3000 ? 3000 : 0;
        later_window = later_window || offset != 0;
        double expected = reference_probability(reference, offset, prompt);
        double actual = whisper_full_get_segment_no_speech_prob(model, i);
        /* Batched versus last-token matrix shapes and float softmax accumulation
         * differ slightly from this independent double-precision reference. */
        bool correct = expected >= 0 && std::abs(expected - actual) < 1e-4;
        passed = passed && correct;
        std::printf("case=%u segment=%d offset=%d reported=%.9f reference=%.9f pass=%d\n",
            scenario, i, offset, actual, expected, correct);
    }
    return passed && (!multiple_windows || later_window);
}

int
main(int argc, char **argv)
{
    if (argc != 2) return 2;
    auto options = whisper_context_default_params();
    options.use_gpu = false;
    auto *model = whisper_init_from_file_with_params(argv[1], options);
    auto *reference = whisper_init_from_file_with_params(argv[1], options);
    bool passed = model && reference;
    if (passed) {
        for (unsigned int scenario = 0; scenario < 3u; ++scenario) {
            bool correct = check_case(model, reference, scenario);
            passed = passed && correct;
        }
    }
    if (reference) whisper_free(reference);
    if (model) whisper_free(model);
    return passed ? 0 : 1;
}
