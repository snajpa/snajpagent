/* SPDX-License-Identifier: GPL-2.0-only */
#include "speech_native.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct capture {
    float *pcm;
    size_t frames;
    size_t capacity;
    size_t calls;
    double start_ms, first_ms;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool block;
    bool entered;
    bool release;
};

static double
milliseconds(void)
{
    struct timespec time;
    assert(!clock_gettime(CLOCK_MONOTONIC, &time));
    return time.tv_sec * 1000.0 + time.tv_nsec / 1000000.0;
}

static int
sink(void *opaque, const float *pcm, size_t frames, uint32_t rate)
{
    struct capture *capture = opaque;
    assert(rate == 24000u && frames <= capture->capacity - capture->frames);
    if (!capture->calls) capture->first_ms = milliseconds() - capture->start_ms;
    for (size_t i = 0u; i < frames; ++i) assert(isfinite(pcm[i]));
    memcpy(capture->pcm + capture->frames, pcm, frames * sizeof(*pcm));
    capture->frames += frames;
    ++capture->calls;
    if (capture->block) {
        assert(!pthread_mutex_lock(&capture->mutex));
        capture->entered = true;
        assert(!pthread_cond_signal(&capture->changed));
        while (!capture->release)
            assert(!pthread_cond_wait(&capture->changed, &capture->mutex));
        assert(!pthread_mutex_unlock(&capture->mutex));
    }
    return 0;
}

static int
failed_sink(void *opaque, const float *pcm, size_t frames, uint32_t rate)
{
    (void)opaque;
    (void)pcm;
    (void)frames;
    (void)rate;
    return -1;
}

static int
utterance(struct Speech *speech, const char *text, snag_speech_sink callback,
    void *opaque, char *error, size_t capacity)
{
    struct SpeechRequest *request = snag_speech_request_new();
    assert(request);
    int status = snag_speech_generate(speech, request, text, callback, opaque, error, capacity);
    snag_speech_request_free(request);
    return status;
}

static void
save(struct capture *capture, const char *directory, const char *name)
{
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s.pcm", directory, name);
    assert(length > 0 && (size_t)length < sizeof(path));
    FILE *file = fopen(path, "wb");
    assert(file);
    for (size_t i = 0u; i < capture->frames; ++i) {
        float value = fminf(1.0f, fmaxf(-1.0f, capture->pcm[i]));
        int16_t sample = (int16_t)(value * 32767.0f);
        unsigned char bytes[2] = {(unsigned char)sample, (unsigned char)((uint16_t)sample >> 8u)};
        assert(fwrite(bytes, 1u, sizeof(bytes), file) == sizeof(bytes));
    }
    assert(!fclose(file));
    printf("%s frames=%zu callbacks=%zu\n", name, capture->frames, capture->calls);
}

static void
complete(struct Speech *speech, struct capture *capture, const char *text,
    const char *directory, const char *name)
{
    char error[512] = {0};
    capture->frames = capture->calls = 0u;
    capture->start_ms = milliseconds();
    int status = utterance(speech, text, sink, capture, error, sizeof(error));
    double elapsed = milliseconds() - capture->start_ms;
    if (status) fprintf(stderr, "generation: %d %s\n", status, error);
    assert(!status && capture->frames && capture->calls);
    save(capture, directory, name);
    printf("%s first_ms=%.3f generation_ms=%.3f pcm_ms=%.3f\n", name, capture->first_ms,
           elapsed, capture->frames / 24.0);
}

struct generation {
    struct Speech *speech;
    struct SpeechRequest *request;
    struct capture *capture;
    int status;
};

static void *
generate(void *opaque)
{
    struct generation *job = opaque;
    char error[512] = {0};
    job->status = snag_speech_generate(job->speech, job->request,
        "This is a longer spoken response. The user can interrupt it while it is being generated.",
        sink, job->capture, error, sizeof(error));
    return NULL;
}

static void
failed_initialization_environment(void)
{
    const char *value = getenv("RAYON_NUM_THREADS");
    char *saved = value ? strdup(value) : NULL;
    assert(!value || saved);
    char error[512] = {0};
    assert(!setenv("RAYON_NUM_THREADS", "7", 1));
    assert(!snag_speech_open(NULL, "fixture.safetensors", error, sizeof(error)));
    value = getenv("RAYON_NUM_THREADS");
    assert(value && !strcmp(value, "7"));
    assert(!snag_speech_open("/nonexistent/snajpagent-speech.json",
        "fixture.safetensors", error, sizeof(error)));
    value = getenv("RAYON_NUM_THREADS");
    assert(value && !strcmp(value, "7"));
    assert(!unsetenv("RAYON_NUM_THREADS"));
    assert(!snag_speech_open("/nonexistent/snajpagent-speech.json",
        "fixture.safetensors", error, sizeof(error)));
    assert(!getenv("RAYON_NUM_THREADS"));
    if (saved) assert(!setenv("RAYON_NUM_THREADS", saved, 1));
    free(saved);
}

int
main(int argc, char **argv)
{
    assert(argc == 4 || argc == 5 || argc == 6);
    failed_initialization_environment();
    const char *threads = getenv("RAYON_NUM_THREADS");
    char *saved_threads = threads ? strdup(threads) : NULL;
    assert(!threads || saved_threads);
    char error[512] = {0};
    double began = milliseconds();
    struct Speech *speech = snag_speech_open(argv[1], argv[2], error, sizeof(error));
    double loaded = milliseconds() - began;
    threads = getenv("RAYON_NUM_THREADS");
    assert(saved_threads ? threads && !strcmp(saved_threads, threads) : !threads);
    free(saved_threads);
    if (argc == 5 && !strcmp(argv[4], "load-error")) {
        assert(!speech && error[0]);
        puts("native speech invalid assets: rejected");
        return 0;
    }
    if (!speech) fprintf(stderr, "load: %s\n", error);
    assert(speech);
    printf("load_ms=%.3f\n", loaded);
    struct capture capture = {.capacity = 24000u * 20u};
    capture.pcm = malloc(capture.capacity * sizeof(*capture.pcm));
    assert(capture.pcm);
    if (argc == 6) {
        assert(!strcmp(argv[4], "fixture"));
        complete(speech, &capture, argv[5], argv[3], "fixture");
        snag_speech_close(speech);
        free(capture.pcm);
        return 0;
    }
    if (argc == 5) {
        assert(!strcmp(argv[4], "eos-error"));
        int status = utterance(speech, "Stop.", sink, &capture, error, sizeof(error));
        assert(status == -1 && capture.frames > 0u);
        assert(strstr(error, "without EOS"));
        snag_speech_close(speech);
        free(capture.pcm);
        puts("native speech exhausted without EOS: error");
        return 0;
    }
    const char *text = "The result is ready. The clock uses a CR2032 battery.";
    complete(speech, &capture, text, argv[3], "first");
    complete(speech, &capture, text, argv[3], "repeat");

    capture.frames = capture.calls = 0u;
    capture.block = true;
    assert(!pthread_mutex_init(&capture.mutex, NULL));
    assert(!pthread_cond_init(&capture.changed, NULL));
    struct generation job = {.speech = speech, .request = snag_speech_request_new(),
        .capture = &capture};
    assert(job.request);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, generate, &job));
    assert(!pthread_mutex_lock(&capture.mutex));
    struct timespec deadline;
    assert(!clock_gettime(CLOCK_REALTIME, &deadline));
    deadline.tv_sec += 30;
    while (!capture.entered)
        assert(!pthread_cond_timedwait(&capture.changed, &capture.mutex, &deadline));
    size_t before_cancel = capture.frames;
    assert(utterance(speech, text, failed_sink, NULL, error, sizeof(error)) == -1);
    assert(strstr(error, "busy"));
    snag_speech_cancel(job.request);
    capture.release = true;
    assert(!pthread_cond_signal(&capture.changed));
    assert(!pthread_mutex_unlock(&capture.mutex));
    assert(!pthread_join(thread, NULL));
    assert(job.status == 1 && capture.frames == before_cancel && capture.calls == 1u);
    capture.block = false;
    snag_speech_cancel(job.request);
    complete(speech, &capture, text, argv[3], "after-cancel");
    snag_speech_request_free(job.request);

    capture.frames = capture.calls = 0u;
    assert(utterance(speech, "\xff", sink, &capture, error, sizeof(error)) == -1);
    assert(!capture.frames && !capture.calls);
    assert(utterance(speech, "", sink, &capture, error, sizeof(error)) == -1);
    assert(!capture.frames && !capture.calls);
    struct SpeechRequest *cancelled = snag_speech_request_new();
    assert(cancelled);
    snag_speech_cancel(cancelled);
    assert(snag_speech_generate(speech, cancelled, text,
        sink, &capture, error, sizeof(error)) == 1);
    assert(!capture.frames && !capture.calls);
    assert(snag_speech_generate(speech, cancelled, text,
        sink, &capture, error, sizeof(error)) == -1);
    snag_speech_request_free(cancelled);
    assert(utterance(speech, text, failed_sink, NULL, error, sizeof(error)) == -1);
    assert(strstr(error, "PCM sink failed"));
    complete(speech, &capture,
        "First, inspect the clock. Then read its label. The final diagnostic word is sparrow.",
        argv[3], "ending");
    snag_speech_close(speech);
    assert(!pthread_cond_destroy(&capture.changed));
    assert(!pthread_mutex_destroy(&capture.mutex));
    free(capture.pcm);
    puts("native speech lifecycle: ok");
    return 0;
}
