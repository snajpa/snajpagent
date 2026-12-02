/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_SPEECH_NATIVE_H
#define SNAJPAGENT_SPEECH_NATIVE_H

#include <stddef.h>
#include <stdint.h>

struct Speech;
struct SpeechRequest;

typedef int (*snag_speech_sink)(void *, const float *, size_t, uint32_t);

/* Initialization preserves the caller's process environment, including failures. */
struct Speech *snag_speech_open(const char *, const char *, char *, size_t);
struct SpeechRequest *snag_speech_request_new(void);
void snag_speech_request_free(struct SpeechRequest *);
void snag_speech_cancel(struct SpeechRequest *);

/* Generation borrows PCM only for the sink call and joins all callbacks before
 * returning: 0 means EOS, 1 cancellation, -1 error. The sink uses the same codes.
 * Requests are single-use; cancel is valid before entry and during generation.
 * Wake a blocked sink before joining the generation owner. Destruction requires
 * exclusion from every operation, including cancel. A partial prefix on error
 * or cancellation is not a complete utterance. */
int snag_speech_generate(struct Speech *, struct SpeechRequest *, const char *,
    snag_speech_sink, void *, char *, size_t);
void snag_speech_close(struct Speech *);

#endif
