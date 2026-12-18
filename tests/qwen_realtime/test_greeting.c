// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qr_cache.h"
#include "qr_greeting.h"

static unsigned checks;
static qr_session_t session;
static int16_t pcm[4800];
qr_profile_result_t qr_profile_load(qr_profile_t *p) { (void)p; abort(); }
qr_profile_result_t qr_profile_save(qr_profile_t *p) { (void)p; abort(); }
const uint8_t *ack_blob(size_t *bytes) { *bytes = 0; return NULL; }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
    exit(EXIT_FAILURE); } ++checks; } while (0)

static qr_action_t receive(const char *json)
{
    qr_event_t event;
    bool silent = session.silent_wake;
    qr_action_t action = qr_session_receive(&session, json, strlen(json), &event);
    if (silent) CHECK(event.silent);
    if (action == QR_BEGIN && event.greeting) qr_greeting_begin(&session);
    if (action == QR_AUDIO) qr_greeting_pcm(pcm, 4800);
    qr_greeting_event(&session, action, &event);
    qr_event_free(&event);
    return action;
}

static void response_audio(void)
{
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"a\"}}");
    receive("{\"type\":\"response.audio.delta\",\"response_id\":\"a\",\"delta\":\"AQI=\"}");
    receive("{\"type\":\"response.audio.done\",\"response_id\":\"a\"}");
}

static void start(bool wake, unsigned hz)
{
    session = (qr_session_t){.phase = QR_READY, .wake_response = wake,
                             .silent_wake = wake && hz == 16000, .output_hz = hz};
    response_audio();
}

#define TRANSCRIPT(line) "{\"type\":\"response.audio_transcript.done\",\"response_id\":\"a\",\"transcript\":\"" line "\"}"
static const char done[] = "{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"completed\"}}";

int main(void)
{
    qr_profile_t profile;
    qr_profile_defaults(&profile);
    qr_cache_init("Tina");
    qr_cache_prepare(&profile);
    qr_cache_clip_t clip;
    for (size_t i = 0; i < 4800; ++i) pcm[i] = ((int)(i % 32) - 16) * 500;
    start(false, 24000);
    receive(TRANSCRIPT("我在呢"));
    receive(done);
    CHECK(!qr_greeting_publish());
    start(true, 24000);
    receive(TRANSCRIPT("嗯？怎么啦！"));
    receive(done);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    qr_greeting_abort(); // Later turns cannot revoke a completed candidate.
    CHECK(qr_greeting_publish() && !qr_greeting_publish());
    size_t old = qr_cache_pick(QR_ACK_WAKE, &clip);
    CHECK(old && clip.samples == 3200);
    start(true, 16000);
    receive("{\"type\":\"response.audio_transcript.delta\",\"response_id\":\"a\",\"delta\":\"在\"}");
    receive("{\"type\":\"response.audio_transcript.delta\",\"response_id\":\"a\",\"delta\":\"呀！\"}");
    receive(done);
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) == old);
    CHECK(qr_greeting_publish());
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) && clip.samples == 4800);
    const char *reject[] = {
        TRANSCRIPT("我在呢，小张"),
        "{\"type\":\"response.function_call_arguments.done\",\"response_id\":\"a\"}",
        "{\"type\":\"response.output_item.done\",\"response_id\":\"a\",\"item\":{\"type\":\"function_call\"}}",
        "{\"type\":\"response.audio_transcript.done\",\"response_id\":\"b\",\"transcript\":\"在呀\"}",
        "{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"incomplete\"}}",
        "{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"cancelled\"}}",
        "{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"completed\","
        "\"output\":[{\"content\":[{\"transcript\":\"今天有约\"}]}]}}",
    };
    for (size_t i = 0; i < sizeof(reject) / sizeof(*reject); ++i) {
        start(true, 24000);
        receive(TRANSCRIPT("我在呢"));
        receive(reject[i]);
        receive(done);
        CHECK(!qr_greeting_publish());
    }
    start(true, 24000);
    receive(done);
    CHECK(!qr_greeting_publish());
    start(true, 24000);
    receive(TRANSCRIPT("在呀"));
    qr_greeting_abort();
    receive(done);
    CHECK(!qr_greeting_publish());
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) && clip.samples == 4800);
    start(true, 24000);
    receive("{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"completed\","
            "\"output\":[{\"type\":\"message\",\"content\":[{\"transcript\":\"找我有什么事呀？\"}]}]}}");
    CHECK(qr_greeting_publish() && qr_cache_pick(QR_ACK_WAKE, &clip) == old);
    // Boot prefetch has no microphone, input ASR or user turn.
    session = (qr_session_t){.phase = QR_WAIT_WAKE_COMMIT, .input_blocked = true, .output_hz = 24000};
    CHECK(receive("{\"type\":\"input_audio_buffer.committed\"}") == QR_WAKE_COMMITTED);
    session.silent_wake = session.wake_response = true;
    response_audio();
    receive(TRANSCRIPT("嗯，我在听。"));
    receive(done);
    CHECK(!session.user_turn && !session.tools_allowed && session.asr == QR_ASR_NONE);
    CHECK(qr_greeting_publish() && qr_cache_pick(QR_ACK_WAKE, &clip) && clip.samples == 3200);
    printf("greeting: %u/%u checks PASS\n", checks, checks);
    return 0;
}
