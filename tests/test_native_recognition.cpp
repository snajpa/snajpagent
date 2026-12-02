/* SPDX-License-Identifier: GPL-2.0-only */
#include <whisper.h>
#include <cstdio>
#include <vector>

static bool
cancel_in_graph(void *opaque)
{
    auto *calls = static_cast<unsigned int *>(opaque);
    /* Permit initial operators, then cancel before the encoder completes. */
    return ++*calls >= 3u;
}

int
main(int argc, char **argv)
{
    if (argc != 2) return 2;
    auto context_options = whisper_context_default_params();
    context_options.use_gpu = false;
    auto *context = whisper_init_from_file_with_params(argv[1], context_options);
    if (!context) return 1;
    auto options = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    options.n_threads = 4;
    options.no_context = true;
    options.language = "auto";
    options.print_progress = options.print_realtime = false;
    options.print_timestamps = options.print_special = false;
    options.abort_callback = cancel_in_graph;
    std::vector<float> input(16000u, 0.0f);
    unsigned int calls[2] = {0u, 0u};
    bool passed = true;
    for (unsigned int attempt = 0u; attempt < 2u; ++attempt) {
        whisper_reset_timings(context);
        options.abort_callback_user_data = &calls[attempt];
        int rc = whisper_full(context, options, input.data(), static_cast<int>(input.size()));
        auto *timings = whisper_get_timings(context);
        bool cancelled = rc != 0 && calls[attempt] >= 3u && timings &&
                         timings->encode_ms == 0.0f && whisper_full_n_segments(context) == 0;
        std::printf("attempt=%u status=%d callbacks=%u encode_ms=%.3f cancelled_in_graph=%d\n",
            attempt, rc, calls[attempt], timings ? timings->encode_ms : -1.0f, cancelled);
        delete timings;
        passed = passed && cancelled;
        if (!passed) break;
    }
    whisper_free(context);
    return passed ? 0 : 1;
}
