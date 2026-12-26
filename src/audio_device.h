/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_AUDIO_DEVICE_H
#define SNAJPAGENT_AUDIO_DEVICE_H
#include "base.h"
struct snag_audio_device;
enum snag_audio_fault_kind {
    SNAG_AUDIO_BUFFER_FAULT = 1,
    SNAG_AUDIO_DEVICE_FAULT = 2,
    SNAG_AUDIO_CAPTURE_LOST = 3
};
struct snag_audio_metrics {
    uint64_t callbacks, callback_ms, capture_frames, raw_energy, filtered_energy, reference_energy;
    uint32_t capture_pending, playback_pending, delivered, gaps, latency_ms;
    int fault;
};
void snag_audio_metrics(const struct snag_audio_device *, struct snag_audio_metrics *);
void snag_audio_debug(struct snag_audio_device *, bool);
/* Device owner alone calls lifecycle and ring APIs. Callbacks move/filter samples.
 * 24 kHz native s16; capture mono, playback mono or stereo. No capture on open
 * unless capture=true. Duplex voice opens with forwarding muted; its owner
 * explicitly unmutes after UI/control checks. Duplex capture preserves raw
 * samples outside rendered echo and its tail, with a constant 20 ms DSP delay.
 * Selection is an exact device name, empty means default. */
int snag_audio_devices(struct snag_buf *, char *, size_t);
int snag_audio_open(bool capture, bool playback, unsigned int channels,
                     const char *, const char *, struct snag_audio_device **, char *, size_t);
#if SNAJPAGENT_AUDIO_DEVICE && SNAJPAGENT_VM && !defined(_WIN32)
#define SNAG_BROWSER_AUDIO 1
int snag_audio_open_web(const char *, bool, bool, unsigned int,
    struct snag_audio_device **, char *, size_t);
#endif
void snag_audio_close(struct snag_audio_device *);
struct snag_audio_recording {
    uint64_t frames[2], dropped[2]; /* 0 is raw microphone, 1 is backend playback. */
    bool failed;
};
int snag_audio_record(struct snag_audio_device *, int session_dir, const char *id);
void snag_audio_close_recorded(struct snag_audio_device *, struct snag_audio_recording *);
/* Optional first-sample position on the 24 kHz application-callback clock,
 * modulo 2^32. It includes muted callbacks, not physical timestamps. Capture
 * faults end forwarding; an empty read leaves the supplied position alone. */
uint32_t snag_audio_capture(struct snag_audio_device *, int16_t *, uint32_t, uint32_t *);
/* Snapshot the latest callback first coordinate and monotonic milliseconds.
 * False leaves both outputs unchanged. The callback never waits for a reader.
 * This clock includes muted frames; it is not a physical ADC timestamp. */
bool snag_audio_capture_clock(struct snag_audio_device *, uint32_t *, uint64_t *);
uint32_t snag_audio_play(struct snag_audio_device *, const int16_t *, uint32_t);
/* Pause rendering at a callback boundary while retaining the queued PCM.
 * Capture stays active. Resume preserves the exact queue and its end marker.
 * The optional cursor has the same backend-delivery semantics as interrupt. */
int snag_audio_pause(struct snag_audio_device *, bool, uint32_t *cursor);
/* Stop queued playback at one callback boundary. The optional cursor counts
 * frames handed to the device backend; it is not an acoustic heard position.
 * Discard also clears a playback pause so subsequent output can play. */
int snag_audio_interrupt(struct snag_audio_device *, uint32_t *cursor);
/* Publish the end of a voice audio item so short/tail audio drains promptly. */
void snag_audio_finish(struct snag_audio_device *);
uint32_t snag_audio_gaps(const struct snag_audio_device *);
/* Muting gates forwarding immediately. Unmute returns 1 until the callback
 * acknowledges mute, then discards old capture and admits only fresh samples. */
int snag_audio_mute(struct snag_audio_device *, bool);
int snag_audio_fault(const struct snag_audio_device *);
uint32_t snag_audio_pending(const struct snag_audio_device *);
uint32_t snag_audio_delivered(const struct snag_audio_device *);
uint32_t snag_audio_latency_ms(const struct snag_audio_device *);
#ifdef SNAJPAGENT_TEST_TRANSPORT_ENDPOINTS
struct snag_audio_device *snag_audio_fixture_duplex(void);
void snag_audio_fixture_period(struct snag_audio_device *, uint32_t);
void snag_audio_fixture_io(struct snag_audio_device *, int16_t *, const int16_t *, uint32_t);
/* Inject a callback inside a playback-control boundary. */
void snag_audio_fixture_interrupt_hook(struct snag_audio_device *, void (*)(void *), void *);
int snag_audio_fixture_capture(void);
int snag_audio_fixture_capture_overrun(struct snag_audio_device *);
#endif
#endif
