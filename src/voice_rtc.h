/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_VOICE_RTC_H
#define SNAJPAGENT_VOICE_RTC_H
#include "base.h"
struct snag_voice_rtc;
struct snag_voice_rtc_metrics {
    uint64_t packets, bytes, late, duplicates, startup_discarded, concealed, decoded_frames;
    uint64_t received_ms, flushes;
    uint32_t timestamp, ssrc, sequence, next_sequence, queued;
};
void snag_voice_rtc_metrics(struct snag_voice_rtc *, struct snag_voice_rtc_metrics *);
int snag_voice_rtc_open(struct snag_voice_rtc **, char *, size_t);
int snag_voice_rtc_offer(struct snag_voice_rtc *, struct snag_buf *);
int snag_voice_rtc_answer(struct snag_voice_rtc *, const char *);
bool snag_voice_rtc_ready(struct snag_voice_rtc *);
/* Observe a 24 kHz callback coordinate and its monotonic time for sender
 * reports. Serialize with input; queued packet timestamps stay source-based. */
int snag_voice_rtc_clock(struct snag_voice_rtc *, uint32_t, uint64_t);
/* Position is the first sample on the continuous 24 kHz capture clock (modulo
 * 2^32). Partial input must be contiguous. Zero frames discard partial capture
 * and reset encoder lookahead at mute; position is then ignored. */
int snag_voice_rtc_input(struct snag_voice_rtc *, const int16_t *, uint32_t, uint32_t);
/* Native media uses 48 kHz RTP timestamps and 24 kHz mono device PCM. */
int snag_voice_rtc_output(struct snag_voice_rtc *, int16_t *, uint32_t);
/* Stop admitting media after a terminal session event; queued RTP remains
 * available to the owner for decoding before transport cleanup. */
void snag_voice_rtc_finish(struct snag_voice_rtc *);
void snag_voice_rtc_flush(struct snag_voice_rtc *);
void snag_voice_rtc_close(struct snag_voice_rtc *);
#if SNAJPAGENT_AUDIO_DEVICE && defined(SNAJPAGENT_TEST_TRANSPORT_ENDPOINTS)
int snag_voice_rtc_fixture_encode(struct snag_voice_rtc *, const int16_t *, unsigned char *, int);
uint32_t snag_voice_rtc_fixture_input(struct snag_voice_rtc *, int16_t *, uint32_t);
void snag_voice_rtc_fixture_packet(struct snag_voice_rtc *, const void *, int, bool);
#endif
#endif
