/* SPDX-License-Identifier: GPL-2.0-only */
#include "av.h"
#include "media.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if SNAJPAGENT_AV
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>

static int
receive_pcm(AVCodecContext *decoder, AVFrame *frame, struct snag_buf *output)
{
    int rc;
    while ((rc = avcodec_receive_frame(decoder, frame)) >= 0) {
        if (frame->format != AV_SAMPLE_FMT_S16 || frame->sample_rate != 16000 ||
            frame->ch_layout.nb_channels != 1) return -1;
        const int16_t *samples = (const int16_t *)frame->data[0];
        for (int first = 0; first < frame->nb_samples;) {
            unsigned char pcm[8192];
            int count = frame->nb_samples - first;
            if (count > 4096) count = 4096;
            for (int i = 0; i < count; ++i) {
                uint16_t bits = (uint16_t)samples[first + i];
                pcm[2 * i] = (unsigned char)bits;
                pcm[2 * i + 1] = (unsigned char)(bits >> 8u);
            }
            size_t bytes = (size_t)count * 2u;
            if (output ? snag_buf_append(output, pcm, bytes)
                       : fwrite(pcm, 1u, bytes, stdout) != bytes)
                return -1;
            first += count;
        }
        av_frame_unref(frame);
    }
    return rc == AVERROR(EAGAIN) || rc == AVERROR_EOF ? 0 : -1;
}

static int
read_flac(void *opaque, uint8_t *data, int size)
{
    FILE *file = opaque;
    size_t n = fread(data, 1u, (size_t)size, file);
    if (n) return (int)n;
    return ferror(file) ? AVERROR(EIO) : AVERROR_EOF;
}

static int
decode(const char *path, struct snag_buf *output)
{
    /* Decode independently with the same protocol-free libraries as the app. */
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    AVFormatContext *format = avformat_alloc_context();
    AVIOContext *io = NULL;
    AVCodecContext *decoder = NULL;
    AVFrame *frame = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    int rc = -1;
    uint8_t *buffer = av_malloc(8192u);
    if (!buffer) goto done;
    io = avio_alloc_context(buffer, 8192, 0, file, read_flac, NULL, NULL);
    if (!io) {
        av_free(buffer);
        goto done;
    }
    if (!frame || !packet || !format) goto done;
    format->pb = io;
    format->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (avformat_open_input(&format, NULL, NULL, NULL) < 0 ||
        format->nb_streams != 1u || format->streams[0]->codecpar->codec_id != AV_CODEC_ID_FLAC)
        goto done;
    decoder = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_FLAC));
    if (!decoder || avcodec_parameters_to_context(decoder, format->streams[0]->codecpar) < 0)
        goto done;
    decoder->thread_count = 1;
    if (avcodec_open2(decoder, avcodec_find_decoder(AV_CODEC_ID_FLAC), NULL) < 0) goto done;
    while ((rc = av_read_frame(format, packet)) >= 0) {
        rc = avcodec_send_packet(decoder, packet);
        av_packet_unref(packet);
        if (rc < 0 || receive_pcm(decoder, frame, output)) { rc = -1; goto done; }
    }
    if (rc != AVERROR_EOF || avcodec_send_packet(decoder, NULL) < 0 ||
        receive_pcm(decoder, frame, output)) { rc = -1; goto done; }
    rc = 0;
done:
    avcodec_free_context(&decoder);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avformat_close_input(&format);
    if (io) av_freep(&io->buffer);
    avio_context_free(&io);
    fclose(file);
    return rc;
}

struct cancellation { unsigned int calls; };
static int
cancel_third(void *opaque, unsigned int wait)
{
    struct cancellation *state = opaque;
    (void)wait;
    return ++state->calls == 3u ? 2 : 0;
}

static int
roundtrip(const float *samples, size_t count, struct snag_buf *encoded, struct snag_buf *decoded)
{
    char error[256] = {0}, path[] = "/tmp/snajpagent-flac.XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    FILE *file = fdopen(fd, "wb");
    if (!file) { close(fd); unlink(path); return -1; }
    int rc = snag_av_flac(samples, count, encoded, NULL, NULL, error, sizeof(error));
    if (!rc && (encoded->len < 5u || memcmp(encoded->data, "!fLaC", 5u))) rc = -1;
    /* The AVIO writer must also patch STREAMINFO after seeking back over audio. */
    if (!rc && (encoded->len < 27u || (encoded->data[5] & 0x7fu))) rc = -1;
    if (!rc) {
        uint64_t total = encoded->data[22] & 0x0fu;
        for (size_t i = 23u; i < 27u; ++i) total = (total << 8u) | encoded->data[i];
        if (total != count) rc = -1;
    }
    if (!rc && fwrite(encoded->data + 1u, 1u, encoded->len - 1u, file) != encoded->len - 1u)
        rc = -1;
    if (fclose(file)) rc = -1;
    if (!rc) rc = decode(path, decoded);
    unlink(path);
    if (rc) fprintf(stderr, "FLAC roundtrip: %s\n", error);
    return rc;
}
#endif

int
main(int argc, char **argv)
{
    char error[256] = {0};
    struct snag_buf encoded = {.max = SNAG_MEDIA_REQUEST_MAX};
    struct snag_buf decoded = {.max = 2u * SNAG_MEDIA_REQUEST_MAX};
    int rc = 1;
#if SNAJPAGENT_AV
    if (argc == 3 && !strcmp(argv[1], "decode")) return decode(argv[2], NULL) ? 1 : 0;
    if (argc != 1) return 2;
    const size_t count = 400u * 16000u + 13u;
    float *samples = calloc(count, sizeof(*samples));
    if (!samples || snag_buf_putc(&encoded, '!')) goto done;
    for (size_t i = 0u; i < 65549u; ++i) samples[i] = (int16_t)(uint16_t)i / 32768.f;
    if (roundtrip(samples, 65549u, &encoded, &decoded) || decoded.len != 65549u * 2u) goto done;
    for (size_t i = 0u; i < 65549u; ++i)
        if (decoded.data[2u * i] != (unsigned char)i ||
            decoded.data[2u * i + 1u] != (unsigned char)((uint16_t)i >> 8u)) goto done;
    encoded.len = 1u;
    const float limits[] = {-2.f, -1.f, -1.5f / 32768.f, -0.5f / 32768.f,
        0.5f / 32768.f, 1.5f / 32768.f, 32767.5f / 32768.f, 1.f, 2.f};
    const int16_t expected[] = {-32768, -32768, -2, 0, 0, 2, 32767, 32767, 32767};
    decoded.len = 0u;
    if (roundtrip(limits, sizeof(limits) / sizeof(*limits), &encoded, &decoded) ||
        decoded.len != sizeof(expected)) goto done;
    for (size_t i = 0u; i < sizeof(expected) / sizeof(*expected); ++i)
        if (decoded.data[2u * i] != (unsigned char)expected[i] ||
            decoded.data[2u * i + 1u] != (unsigned char)((uint16_t)expected[i] >> 8u)) goto done;
    encoded.len = 1u;
    encoded.max = SIZE_MAX;
#if SIZE_MAX > INT64_MAX
    if (!snag_av_flac(samples, 1u, &encoded, NULL, NULL, error, sizeof(error)) ||
        encoded.len != 1u) goto done;
    encoded.max = SNAG_MEDIA_REQUEST_MAX;
    if (!snag_av_flac(samples, SIZE_MAX, &encoded, NULL, NULL, error, sizeof(error)) ||
        encoded.len != 1u) goto done;
#else
    if (snag_av_flac(samples, 1u, &encoded, NULL, NULL, error, sizeof(error)) ||
        encoded.len <= 1u) goto done;
    encoded.len = 1u;
#endif
    encoded.max = 32u;
    if (!snag_av_flac(samples, 65549u, &encoded, NULL, NULL, error, sizeof(error)) ||
        encoded.len != 1u || encoded.data[0] != '!') goto done;
    uint32_t random = 17u;
    for (size_t i = 0u; i < 65549u; ++i) {
        random = random * 1664525u + 1013904223u;
        samples[i] = (int16_t)(uint16_t)(random >> 16u) / 32768.f;
    }
    encoded.max = 12000u;
    if (!snag_av_flac(samples, 65549u, &encoded, NULL, NULL, error, sizeof(error)) ||
        encoded.len != 1u || encoded.data[0] != '!') goto done;
    encoded.max = SNAG_MEDIA_REQUEST_MAX;
    struct cancellation cancel = {0};
    if (snag_av_flac(samples, 65549u, &encoded, cancel_third, &cancel, error, sizeof(error)) != 2 ||
        cancel.calls != 3u || encoded.len != 1u || encoded.data[0] != '!') goto done;
    samples[3] = NAN;
    if (!snag_av_flac(samples, 7u, &encoded, NULL, NULL, error, sizeof(error)) ||
        encoded.len != 1u || encoded.data[0] != '!') goto done;
    memset(samples, 0, count * sizeof(*samples));
    decoded.len = 0u;
    if (roundtrip(samples, count, &encoded, &decoded) || decoded.len != count * 2u) goto done;
    for (size_t i = 0u; i < decoded.len; ++i) if (decoded.data[i]) goto done;
    fprintf(stderr, "FLAC: exact PCM16 range/tail/400s, bounded output, "
                    "cancellation, invalid input\n");
    rc = 0;
done:
    free(samples);
#else
    (void)argc;
    (void)argv;
    float sample = 0.f;
    if (snag_av_flac(&sample, 1u, &encoded, NULL, NULL, error, sizeof(error)) < 0 && !encoded.len)
        rc = 0;
#endif
    snag_buf_free(&decoded);
    snag_buf_free(&encoded);
    return rc;
}
