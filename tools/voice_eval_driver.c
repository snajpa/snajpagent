/* SPDX-License-Identifier: GPL-2.0-only */
#include "app_internal.h"
#include "auth.h"
#include "config.h"
#include "provider.h"
#include "secret.h"
#include "snajpagent.h"
#include "voice.h"
#include "voice_rtc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Live protocol/media with the real owner's startup/context framing. Only a
 * fresh synthetic journal is opened; no devices or working inference run. */
struct evaluation {
    struct snag_voice *voice;
    struct snag_voice_socket *socket;
    struct snag_voice_rtc *rtc;
    struct snag_secret_set secrets;
    struct app_state host;
    struct snag_config host_config;
    bool host_initialized, host_ui_ready, host_ready;
    uint64_t started, deadline, first_audio;
    uint64_t decoded, played;
    char call[513];
    char error[512];
    bool returned, secrets_ready, input_started, near_started;
};

static volatile sig_atomic_t stopped;

static void
stop(int signal_number)
{
    (void)signal_number;
    stopped = 1;
}

static int
pump(void *opaque, unsigned int wait)
{
    struct evaluation *e = opaque;
    if (stopped || snag_monotonic_ms() >= e->deadline) return 2;
    if (wait) snag_sleep_ms(wait > 10u ? 10u : wait);
    return 0;
}

/* Only selected protocol facts reach disk; SDP, credentials and complete session
 * responses are deliberately absent. Apply the product secret filter as well. */
static int
emit(struct evaluation *e, const char *kind, json_t *data)
{
    json_t *event = data ? json_pack("{s:s,s:I,s:o}", "kind", kind, "ms",
        (json_int_t)(snag_monotonic_ms() - e->started), "data", data) : NULL;
    int rc = event ? snag_wire_value_redact(&event, &e->secrets.wire, SNAG_WIRE_BODY_MAX,
        e->error, sizeof(e->error)) : -1;
    if (!rc) rc = json_dumpf(event, stdout, JSON_COMPACT);
    if (!rc && (fputc('\n', stdout) == EOF || fflush(stdout))) rc = -1;
    json_decref(event);
    return rc;
}

static int
send_event(void *opaque, const json_t *event)
{
    struct evaluation *e = opaque;
    if (!e->socket) return -1;
    if (e->host_ready && snag_string_in(snag_json_string(event, "type"),
            "session.context.append delegation.context.append")) {
        json_t *events = json_pack("[O]", event);
        int rc = events ? snag_app_voice_fixture_frames(&e->host, e->socket, events,
            pump, e) : -1;
        json_decref(events);
        return rc;
    }
    char *wire = json_dumps(event, JSON_COMPACT);
    if (!wire) return -1;
    size_t size = strlen(wire);
    size_t offset = 0u;
    int rc = 0;
    while (offset < size) {
        if (pump(e, 0u) || snag_provider_voice_send(e->socket, wire, size, &offset,
                e->error, sizeof(e->error)) < 0) {
            rc = -1;
            break;
        }
        if (offset < size) snag_provider_voice_wait(e->socket, true, 10u);
    }
    free(wire);
    return rc;
}

static int
notice(void *opaque, const json_t *event)
{
    struct evaluation *e = opaque;
    const char *type = snag_json_string(event, "type");
    if (type && !strcmp(type, "voice_handoff")) {
        if (e->call[0] || !snag_strcpy(e->call, sizeof(e->call),
                snag_json_string(event, "call_id"))) {
            return -1;
        }
    }
    return emit(e, "notice", json_deep_copy(event));
}

static uint64_t
active_samples(const int16_t *pcm, uint32_t frames)
{
    uint64_t count = 0u;
    for (uint32_t i = 0u; i < frames; ++i)
        count += pcm[i] > 64 || pcm[i] < -64;
    return count;
}

static int
play(void *opaque, const char *item, const int16_t *pcm, uint32_t frames)
{
    struct evaluation *e = opaque;
    (void)item;
    e->played += active_samples(pcm, frames);
    return 0;
}

static uint32_t
interrupt(void *opaque)
{
    (void)opaque;
    /* No physical playback or heard-position claim in this evaluation. */
    return 0u;
}

static int
queue_context(struct evaluation *e)
{
    struct snag_session *session = &e->host.session;
    struct snag_response_graph graph = {0};
    int rc = snag_response_graph_add_public(&graph, SNAG_ITEM_ASSISTANT,
        SNAG_PHASE_COMMENTARY, "evaluation-progress",
        "Historical working-model result: Copper Otter's blue dial test passed. "
        "The dial is now green. We are checking its battery next.");
    json_t *completed = !rc ? json_pack("{s:s,s:s,s:i,s:s,s:s,s:O,s:{s:i,s:i,s:i,s:i}}",
        "turn_id", session->active_turn_id, "response_id", session->active_response_id,
        "cycle", 1, "status", "completed", "provider_response_id", "fixture", "items",
        graph.items, "usage", "input_tokens", 0, "output_tokens", 0,
        "reasoning_tokens", 0, "total_tokens", 0) : NULL;
    if (!rc) rc = completed ? snag_session_commit(session, "response_completed",
        json_incref(completed), NULL, e->error, sizeof(e->error)) : -1;
    if (!rc) snag_app_voice_event(&e->host, "response_completed", completed);
    json_decref(completed);
    snag_response_graph_free(&graph);
    if (!rc) rc = snag_app_voice_service(&e->host);
    return rc;
}

static int
publish_context(struct evaluation *e)
{
    json_t *events = snag_app_voice_fixture_background(&e->host, true);
    int rc = json_array_size(events) ? 0 : snag_errorf(e->error, sizeof(e->error),
        "Session owner did not publish synthetic working progress");
    /* The publisher has already queued these events. Flush that queue once;
     * passing its snapshot back to owner_send would duplicate the update. */
    if (!rc) rc = snag_app_voice_fixture_frames(&e->host, e->socket, NULL, pump, e);
    if (!rc) rc = emit(e, "context_sent", json_pack("{s:s,s:O}",
        "constructor", "session_owner", "events", events));
    json_decref(events);
    return rc;
}

static int
protocol_event(struct evaluation *e, const json_t *event)
{
    const char *type = snag_json_string(event, "type");
    if (!type) return -1;
    /* Transcript deltas catch speech which never reaches a completed turn. */
    if (!strcmp(type, "turn.done") || !strcmp(type, "turn.created") ||
        !strcmp(type, "input_transcript.added") ||
        !strcmp(type, "output_transcript.added") || !strcmp(type, "error")) {
        if (emit(e, "provider", json_deep_copy(event)) < 0) return -1;
    }
    return snag_voice_event(e->voice, event, e->error, sizeof(e->error));
}

/* PCM fixtures are explicitly little-endian, including on big-endian hosts. */
static int
read_pcm(FILE *file, int16_t pcm[480])
{
    unsigned char bytes[960] = {0};
    size_t size = fread(bytes, 1u, sizeof(bytes), file);
    if (ferror(file) || size % 2u) return -1;
    for (size_t i = 0u; i < 480u; ++i) {
        uint16_t value = (uint16_t)bytes[2u * i] | (uint16_t)bytes[2u * i + 1u] << 8u;
        pcm[i] = (int16_t)value;
    }
    return 0;
}

static int
fixture_source(struct evaluation *e, FILE *input, FILE *near, uint64_t elapsed,
    uint64_t now, FILE **source)
{
    *source = NULL;
    if (near && e->first_audio && now - e->first_audio >= 600u) {
        if (!e->near_started && emit(e, "near_started", json_object()) < 0) return -1;
        e->near_started = true;
        *source = near;
    } else if (input && elapsed >= 2500u) {
        if (!e->input_started && emit(e, "input_started", json_object()) < 0) return -1;
        e->input_started = true;
        *source = input;
    }
    return 0;
}

static int
decoded_output(struct evaluation *e, const int16_t *pcm, uint32_t frames,
    bool primary_done, uint64_t now)
{
    uint64_t active = active_samples(pcm, frames);
    e->decoded += active;
    /* Startup speech remains audible failure evidence. Only output after the
     * complete primary fixture can start the interruption fixture's clock. */
    if (active && primary_done && !e->first_audio) e->first_audio = now;
    return snag_voice_native_output(e->voice, pcm, frames);
}

static int
send_queued(struct evaluation *e, uint64_t *queued_at)
{
    if (snag_voice_progress(e->voice, e->call,
            "Host interface update:\nCoding request is queued.",
            e->error, sizeof(e->error)) < 0) return -1;
    if (emit(e, "queue_ack_sent", json_object()) < 0) return -1;
    *queued_at = snag_monotonic_ms();
    return 0;
}

static int
conversation(struct evaluation *e, const char *name, FILE *input, FILE *near)
{
    bool silence = !strcmp(name, "silence");
    bool context_queued = false;
    bool context_sent = false;
    uint64_t media_start = 0u;
    uint64_t next_audio = 0u;
    uint64_t next_metrics = 0u;
    uint64_t queued_at = 0u;
    uint32_t position = 0u;
    uint64_t end = snag_monotonic_ms() + (silence ? 12000u : 35000u);
    struct snag_buf frame = {.max = 2u * 1024u * 1024u};
    int rc = -1;

    while (!pump(e, 0u) && snag_monotonic_ms() < end) {
        uint64_t now = snag_monotonic_ms();
        if (snag_voice_rtc_ready(e->rtc) && now >= next_audio) {
            if (!media_start) {
                media_start = now;
                next_audio = now;
                if (emit(e, "media_ready", json_object()) < 0) goto done;
            }
            if (!context_queued && now - media_start >= 1000u) {
                if (queue_context(e) < 0) goto done;
                context_queued = true;
            }
            int16_t pcm[480] = {0};
            FILE *source = NULL;
            if (fixture_source(e, input, near, now - media_start, now, &source) < 0)
                goto done;
            if (source && read_pcm(source, pcm) < 0) goto done;
            /* File samples use the scheduled source timeline even when the
             * sender drains a backlog after a delayed control response. */
            if (snag_voice_rtc_clock(e->rtc, position, next_audio) < 0 ||
                snag_voice_rtc_input(e->rtc, pcm, 480u, position) < 0) goto done;
            position += 480u;
            next_audio += 20u;
            if (now > next_audio && now - next_audio > 2000u) {
                snprintf(e->error, sizeof(e->error), "Synthetic capture clock stalled");
                goto done;
            }
        }
        /* Drain at most one jitter queue per iteration, then service events. */
        for (unsigned int i = 0u; i < 8u; ++i) {
            int16_t pcm[2880];
            int frames = snag_voice_rtc_output(e->rtc, pcm, 2880u);
            if (frames < 0) goto done;
            if (!frames) break;
            if (decoded_output(e, pcm, (uint32_t)frames, input && feof(input), now) < 0)
                goto done;
        }
        if (context_queued && !context_sent && snag_voice_background_ready(e->voice, 0u, now)) {
            if (publish_context(e) < 0) goto done;
            context_sent = true;
        }
        if (e->call[0] && !queued_at && snag_voice_result_ready(e->voice)) {
            if (send_queued(e, &queued_at) < 0) goto done;
        }
        if (queued_at && !e->returned && snag_monotonic_ms() - queued_at >= 3000u &&
            snag_voice_result_ready(e->voice)) {
            const char *result = "Synthetic working-model result: The project files specify "
                "one AA battery. The inspection is complete; no files were changed.";
            if (snag_voice_result(e->voice, e->call, result, e->error, sizeof(e->error)) < 0)
                goto done;
            e->returned = true;
            if (emit(e, "result_sent", json_pack("{s:s}", "text", result)) < 0) goto done;
        }
        if (now >= next_metrics) {
            if (emit(e, "media", json_pack("{s:I,s:I,s:b}", "decoded_active",
                    (json_int_t)e->decoded, "played_active", (json_int_t)e->played,
                    "result_ready", snag_voice_result_ready(e->voice))) < 0) goto done;
            next_metrics = now + 100u;
        }
        int received = snag_provider_voice_receive(e->socket, &frame, e->error, sizeof(e->error));
        if (received < 0) goto done;
        if (!received) {
            snag_provider_voice_wait(e->socket, false, 2u);
            continue;
        }
        json_t *event = json_loadb((char *)frame.data, frame.len, 0u, NULL);
        int accepted = event ? protocol_event(e, event) : -1;
        json_decref(event);
        snag_buf_reset(&frame);
        if (accepted) goto done;
    }
    if (stopped || snag_monotonic_ms() >= e->deadline || !media_start || !context_sent) goto done;
    rc = emit(e, "finished", json_pack("{s:I,s:I,s:I,s:b}", "captured_frames",
        (json_int_t)position, "decoded_active", (json_int_t)e->decoded, "played_active",
        (json_int_t)e->played, "result_sent", e->returned));

done:
    snag_buf_free(&frame);
    return rc;
}

static int
close_call(struct evaluation *e)
{
    /* Retain a provider close acknowledgement/usage when available. A transport
     * disconnect alone does not prove remote completion or final billing. */
    e->deadline = snag_monotonic_ms() + 3000u;
    stopped = 0;
    json_t *command = json_pack("{s:s}", "type", "session.close");
    bool sent = command && send_event(e, command) == 0;
    json_decref(command);
    bool acknowledged = false;
    struct snag_buf frame = {.max = 2u * 1024u * 1024u};
    while (sent && !pump(e, 0u)) {
        int received = snag_provider_voice_receive(e->socket, &frame, e->error, sizeof(e->error));
        if (received < 0) break;
        if (!received) {
            snag_provider_voice_wait(e->socket, false, 10u);
            continue;
        }
        json_t *event = json_loadb((char *)frame.data, frame.len, 0u, NULL);
        const char *type = snag_json_string(event, "type");
        acknowledged = type && !strcmp(type, "session.closed");
        int rc = acknowledged ? emit(e, "session_closed", json_deep_copy(event)) : 0;
        json_decref(event);
        snag_buf_reset(&frame);
        if (rc < 0) {
            snag_buf_free(&frame);
            return rc;
        }
        if (acknowledged) break;
    }
    snag_buf_free(&frame);
    return emit(e, "finalization", json_pack("{s:b,s:b}",
        "close_sent", sent, "close_acknowledged", acknowledged));
}

static void
host_close(struct evaluation *e)
{
    if (!e->host_initialized) return;
    snag_app_voice_close(&e->host);
    if (e->host_ui_ready) snag_ui_free(&e->host.ui);
    snag_session_close(&e->host.session);
    snag_store_close(&e->host.store);
    snag_config_free(&e->host_config);
    e->host_initialized = e->host_ui_ready = e->host_ready = false;
}

static int
host_response_begin(struct evaluation *e)
{
    struct app_state *app = &e->host;
    app->turn_provider = &e->host_config.providers[0];
    app->turn_model = "fixture";
    app->turn_effort = "medium";
    struct snag_instruction_set instructions = {0};
    struct snag_context_projection projection = {0};
    json_t *steering = json_array();
    int rc = steering ? snag_context_build(&app->session, "fixture", "medium", 1u,
        steering, 0u, false, &e->host_config, NULL, &instructions, NULL, &projection,
        e->error, sizeof(e->error), NULL) : -1;
    char hash[SNAG_SHA256_HEX_LEN + 1u];
    const char *source = "Synthetic voice evaluation";
    snag_sha256_hex(source, strlen(source), hash);
    if (!rc) {
        json_t *started = snag_app_response_started_data(app, app->session.active_turn_id,
            app->session.active_turn_id, 1u, &projection, "unknown", hash, steering);
        rc = started ? snag_session_commit(&app->session, "response_started", started,
            NULL, e->error, sizeof(e->error)) : -1;
    }
    json_decref(steering);
    snag_context_projection_free(&projection);
    return rc;
}

static int
host_prepare(struct evaluation *e, json_t *session, const char *path)
{
    if (snag_mkdir_private(path) < 0)
        return snag_errorf(e->error, sizeof(e->error), "Cannot create fresh synthetic state: %s",
            strerror(errno));
    char *directory = snag_realpath(path);
    if (!directory) return -1;
    snag_config_init(&e->host_config);
    e->host.config = &e->host_config;
    snag_store_init(&e->host.store);
    snag_session_init(&e->host.session);
    e->host_initialized = true;
    int rc = snag_ui_init(&e->host.ui);
    if (!rc) e->host_ui_ready = true;
    if (!rc) rc = snag_store_open(&e->host.store, directory, e->error, sizeof(e->error));
    if (!rc) rc = snag_session_create(&e->host.store, &e->host.session, directory,
        e->host_config.providers[0].name, "fixture", "medium", e->error, sizeof(e->error));
    free(directory);
    if (rc) return rc;
    /* Select native framing without copying credentials or existing sessions
     * into the synthetic host. The separate configured provider makes the call. */
    strcpy(e->host_config.providers[0].base_url, "http://127.0.0.1/backend-api/codex");
    const char *roles[] = {"user", "assistant"};
    const char *texts[] = {
        "We are building a toy observatory clock named Copper Otter.",
        "We agreed to test its blue dial."
    };
    for (size_t i = 0u; i < 2u; ++i) {
        json_t *record = json_pack("{s:s,s:s,s:s,s:{s:s,s:s,s:s,s:s}}", "connection_id",
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "provider", "native", "model", "fixture",
            "event", "type", "voice_transcript", "speaker", roles[i], "item_id", roles[i],
            "text", texts[i]);
        if (!record || snag_session_commit(&e->host.session, "voice_event", record,
                NULL, e->error, sizeof(e->error)) < 0) return -1;
    }
    json_t *turn = json_pack("{s:{s:s,s:s,s:n,s:s,s:s,s:s,s:i,s:i,s:i,s:i,s:b},"
                            "s:s,s:b,s:o,s:n,s:n,s:s,s:s,s:I,s:s}",
        "config", "capability_version", SNAJPAGENT_CAPABILITY_VERSION, "effort", "medium",
        "max_output_tokens", "model", "fixture", "provider", e->host.session.default_provider,
        "profile_id", SNAJPAGENT_PROFILE_ID, "prompt_schema", 1, "replay_schema", 1,
        "tool_schema", 1, "max_parallel_commands", 4, "parallel_tool_calls", 1,
        "input_kind", "direct", "read_only", 0, "instructions", json_array(), "queue_id",
        "queue_seq", "text", "Continue the Copper Otter clock checks.", "turn_id",
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "turn_number", (json_int_t)1, "cwd",
        e->host.session.cwd);
    if (!turn || snag_session_commit(&e->host.session, "turn_started", turn,
            NULL, e->error, sizeof(e->error)) < 0 ||
        host_response_begin(e) < 0 ||
        snag_app_voice_fixture(&e->host, NULL, false) < 0 ||
        snag_app_voice_service(&e->host) < 0) return -1;
    json_t *startup = snag_app_voice_fixture_initial(&e->host);
    json_t *items = json_object_get(startup, "initial_items");
    json_t *host = json_array_get(items, 0u);
    rc = json_array_size(items) == 1u && host
        ? json_array_append(json_object_get(session, "initial_items"), host) : -1;
    if (!rc) rc = emit(e, "host_startup", json_pack("{s:s,s:O}",
        "constructor", "session_owner", "item", host));
    json_decref(startup);
    if (!rc) e->host_ready = true;
    return rc;
}

int snag_voice_eval_cli(int, char **);

int
main(int argc, char **argv)
{
    /* Re-executed owner/frontends inherit this explicit evaluation opt-in. */
    const char *owner = getenv("SNAG_VOICE_EVAL_OWNER");
    if (owner && !strcmp(owner, "allow-live")) return snag_voice_eval_cli(argc, argv);
    if (argc != 9 || strcmp(argv[1], "--allow-live") ||
        (strcmp(argv[5], "silence") && strcmp(argv[5], "recall") &&
            strcmp(argv[5], "delegation") && strcmp(argv[5], "barge"))) {
        fprintf(stderr, "usage: voice-eval-driver --allow-live CONFIG STATE_ROOT "
            "PROVIDER CASE INPUT_PCM INTERRUPT_PCM HOST_STATE\n");
        return 2;
    }
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    struct evaluation e = {0};
    e.started = snag_monotonic_ms();
    e.deadline = e.started + 75000u;
    struct snag_config config;
    snag_config_init(&config);
    struct snag_credential credential = {0};
    struct snag_audio_config audio;
    struct snag_buf offer = {.max = 32768u};
    struct snag_buf answer = {.max = 32768u};
    FILE *input = NULL;
    FILE *near = NULL;
    json_t *session = NULL;
    int root = -1;
    int rc = 1;
    const char *phase = "configuration";
    const char *safe_error = "Configuration, credential or fixture unavailable";
    root = open(argv[3], O_RDONLY | O_DIRECTORY);
    if (root < 0 || snag_config_load(&config, argv[2], argv[3], e.error, sizeof(e.error)) < 0)
        goto done;
    if (strcmp(argv[4], "-") &&
        !snag_strcpy(config.audio.provider, sizeof(config.audio.provider), argv[4])) goto done;
    const struct snag_provider_config *provider =
        snag_provider_audio_config(&config, config.provider, &audio);
    if (!provider || !snag_provider_native_audio(provider)) {
        phase = "provider_selection";
        safe_error = "This evaluation requires a configured native provider";
        goto done;
    }
    phase = "fixtures";
    if (strcmp(argv[5], "silence")) {
        input = fopen(argv[6], "rb");
        if (!input) goto done;
    }
    if (!strcmp(argv[5], "barge")) {
        near = fopen(argv[7], "rb");
        if (!near) goto done;
    }
    phase = "authentication";
    if (snag_auth_read(root, provider, false, NULL, &credential, pump, &e,
            e.error, sizeof(e.error)) != 0 ||
        snag_secret_set_build(&e.secrets, &config, &credential, e.error, sizeof(e.error)) < 0)
        goto done;
    e.secrets_ready = true;
    if (emit(&e, "configuration", json_pack("{s:s,s:s,s:s,s:s,s:s}", "version",
            SNAJPAGENT_VERSION, "provider", audio.provider, "model", audio.realtime_model,
            "voice", audio.voice, "case", argv[5])) < 0) goto done;
    struct snag_voice_io io = {send_event, notice, play, interrupt};
    json_t *tools = json_array();
    e.voice = tools ? snag_voice_new(&io, &e, audio.realtime_model, audio.transcribe_model,
        audio.voice, tools) : NULL;
    json_decref(tools);
    session = e.voice ? snag_voice_native_session(e.voice) : NULL;
    phase = "host_framing";
    if (!session || host_prepare(&e, session, argv[8]) < 0) goto done;
    phase = "media_offer";
    if (snag_voice_rtc_open(&e.rtc, e.error, sizeof(e.error)) < 0) goto done;
    uint64_t offer_deadline = snag_monotonic_ms() + 15000u;
    int offered = 0;
    while (!pump(&e, 10u) && snag_monotonic_ms() < offer_deadline) {
        offered = snag_voice_rtc_offer(e.rtc, &offer);
        if (offered) break;
    }
    if (offered != 1) goto done;
    phase = "call_creation";
    char call[257];
    struct snag_provider_failure failure = {0};
    const struct snag_provider_connection connection = {
        .config = &config, .provider = provider, .credential = &credential,
        .session_id = e.host.session.id, .pump = pump, .pump_opaque = &e};
    if (snag_provider_voice_call(&connection, (char *)offer.data, session,
            &answer, call, &failure, e.error, sizeof(e.error))) {
        emit(&e, "call_failure", json_pack("{s:I,s:s,s:s}", "http_status",
            (json_int_t)failure.http_status, "code", failure.code, "type", failure.type));
        goto done;
    }
    phase = "sideband_attachment";
    if (snag_voice_rtc_answer(e.rtc, (char *)answer.data) < 0 ||
        snag_provider_voice_attach(provider, &credential, call, pump, &e, &e.socket,
            e.error, sizeof(e.error)) != 0 ||
        snag_voice_begin(e.voice, e.error, sizeof(e.error)) < 0) goto done;
    /* The provider call has received the startup document. Mark that boundary
     * complete before the fixture starts publishing subsequent observations. */
    json_t *remaining = snag_app_voice_fixture_context(&e.host);
    if (remaining) {
        json_decref(remaining);
        goto done;
    }
    phase = "conversation";
    if (conversation(&e, argv[5], input, near) < 0) goto done;
    rc = 0;

done:
    if (rc) {
        /* Configuration/authentication errors can precede a complete secret set. */
        emit(&e, "failure", json_pack("{s:s,s:s,s:b}", "phase", phase,
            "message", e.secrets_ready ? e.error : safe_error,
            "interrupted", stopped != 0));
    }
    if (e.socket && close_call(&e) < 0) rc = 1;
    snag_provider_voice_close(e.socket);
    snag_voice_rtc_close(e.rtc);
    snag_voice_free(e.voice);
    host_close(&e);
    if (input) fclose(input);
    if (near) fclose(near);
    json_decref(session);
    snag_buf_free(&offer);
    snag_buf_free(&answer);
    snag_secret_set_free(&e.secrets);
    snag_credential_clear(&credential);
    snag_config_free(&config);
    if (root >= 0) close(root);
    return rc;
}
