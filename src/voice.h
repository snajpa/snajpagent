/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_VOICE_H
#define SNAJPAGENT_VOICE_H
#include "base.h"
#include "snag_jansson.h"

/* Live handoff staging shares the eight-input ASR bound. Durable queued work
 * belongs to the session, not this connection-local correlation window. */
#define SNAG_VOICE_HANDOFFS 8u

/* A validated temporary provider error ended this protocol instance. The
 * owner may replace it; retained work and media must not be replayed. */
#define SNAG_VOICE_RETRY (-2)
/* A verified capacity rejection requires a smaller historical prefix before
 * replacing the connection; retrying unchanged history is insufficient. */
#define SNAG_VOICE_CAPACITY (-3)

/* Realtime protocol state has one owner and no device, journal, UI or executor.
 * Hooks borrow their inputs. The desktop owner queues notices to the existing
 * session owner; only that owner may accept a coding handoff durably. */
struct snag_voice;
struct snag_provider_failure;
struct snag_voice_io {
    int (*send)(void *,const json_t *);
    /* Positive for a handoff means busy: acknowledge without admission. */
    int (*notice)(void *,const json_t *);
    /* Zero frames marks audio end; release a short prefill without waiting. */
    int (*play)(void *,const char *item,const int16_t *,uint32_t);
    /* Stop output first; return conservative played ms of its current item. */
    uint32_t (*interrupt)(void *);
};
struct snag_voice *snag_voice_new(const struct snag_voice_io *,void *,const char *model,
    const char *transcribe_model, const char *voice, const json_t *tools);
void snag_voice_free(struct snag_voice *);
int snag_voice_begin(struct snag_voice *,char *,size_t);
/* Select native call semantics before begin; caller owns the returned session. */
json_t *snag_voice_native_session(struct snag_voice *);
int snag_voice_native_output(struct snag_voice *,const int16_t *,uint32_t);
/* Fixed 180 ms onset retention; optional output may alias input. The speech
 * gate protects an active render reference, not quiet input during listening. */
#define SNAG_VOICE_INPUT_DELAY_FRAMES 4320u
int snag_voice_native_capture(
    struct snag_voice *, const int16_t *, int16_t *, uint32_t, bool echo_active);
/* Confirmed native speech or public VAD; delegation results wait only for this. */
bool snag_voice_user_speaking(const struct snag_voice *);
/* Owner-only scheduling check; now is monotonic milliseconds. */
bool snag_voice_background_ready(struct snag_voice *, uint32_t pending_frames, uint64_t now);
/* Public staging replaces its snapshot; native state is append-only data. */
int snag_voice_context(struct snag_voice *,const json_t *,char *,size_t);
/* Append a passive journal observation; never requests speech or coding work. */
int snag_voice_observe(struct snag_voice *, const json_t *, char *, size_t);
int snag_voice_event(struct snag_voice *,const json_t *,char *,size_t);
/* Retain validated transport facts through the same notice/stop path as errors
 * received in the event stream. The session owner filters the public copy. */
int snag_voice_failure(struct snag_voice *, const struct snag_provider_failure *, char *, size_t);
/* Public responses correlate to committed audio and its final ASR. Native
 * client delegation is its own handoff boundary; later ASR remains history. */
int snag_voice_respond(struct snag_voice *,bool drained,char *,size_t);
int snag_voice_input(struct snag_voice *,const int16_t *,uint32_t,char *,size_t);
int snag_voice_mute(struct snag_voice *,bool,char *,size_t);
int snag_voice_result(struct snag_voice *,const char *call,const char *result,char *,size_t);
int snag_voice_progress(struct snag_voice *, const char *call, const char *text, char *, size_t);
int snag_voice_output(struct snag_voice *, const char *text, char *, size_t);
bool snag_voice_ready(const struct snag_voice *);
#endif
