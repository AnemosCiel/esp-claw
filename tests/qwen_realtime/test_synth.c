// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "qr_synth_protocol.h"

static unsigned checks;
// The shared protocol links the persona module. A background voice render
// must not load or update the user's local profile, even on failure.
qr_profile_result_t qr_profile_load(qr_profile_t *p) { (void)p; abort(); }
qr_profile_result_t qr_profile_save(qr_profile_t *p) { (void)p; abort(); }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
    exit(EXIT_FAILURE); } ++checks; } while (0)

static qr_synth_action_t receive(qr_synth_reply_t *r, const char *json)
{
    qr_event_t event;
    qr_synth_action_t result = qr_synth_accept(r, 0, "Tina", json, strlen(json), &event);
    qr_event_free(&event);
    return result;
}

int main(void)
{
    char update[1024];
    CHECK(qr_synth_update(update, sizeof(update), 0, "Tina"));
    cJSON *root = cJSON_Parse(update);
    const cJSON *session = cJSON_GetObjectItemCaseSensitive(root, "session");
    CHECK(cJSON_IsObject(session));
    CHECK(!cJSON_GetObjectItemCaseSensitive(session, "tools"));
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(session, "turn_detection")));
    CHECK(strstr(update, "在呀") && strstr(update, "轻快有元气"));
    cJSON_Delete(root);
    CHECK(qr_synth_update(update, sizeof(update), 10, "Cici") && strstr(update, "温柔从容"));
    CHECK(qr_synth_update(update, sizeof(update), 8, "Momo") && strstr(update, "自然俏皮"));
    CHECK(!qr_synth_update(update, sizeof(update), 11, "Tina"));
    CHECK(!qr_synth_update(update, sizeof(update), 0, "Unknown"));
    CHECK(!qr_synth_update(update, 16, 0, "Momo"));

    qr_synth_reply_t r = {0};
    CHECK(receive(&r, "{\"type\":\"session.created\"}") == QR_SYNTH_UPDATE);
    qr_synth_reply_t copy = r;
    CHECK(receive(&copy, "{\"type\":\"session.updated\",\"session\":{\"voice\":\"Cici\"}}") == QR_SYNTH_ERROR);
    CHECK(receive(&r, "{\"type\":\"session.updated\",\"session\":{\"voice\":\"Tina\"}}") == QR_SYNTH_INPUT);
    CHECK(receive(&r, "{\"type\":\"input_audio_buffer.committed\"}") == QR_SYNTH_CREATE);
    CHECK(receive(&r, "{\"type\":\"response.created\",\"response\":{\"id\":\"a\"}}") == QR_SYNTH_MORE);
    CHECK(receive(&r, "{\"type\":\"response.audio.delta\",\"response_id\":\"a\",\"delta\":\"AQI=\"}") == QR_SYNTH_AUDIO);
    CHECK(receive(&r, "{\"type\":\"response.audio.done\",\"response_id\":\"a\"}") == QR_SYNTH_MORE);
    static const char complete[] = "{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"completed\"}}";
    copy = r;
    CHECK(receive(&copy, complete) == QR_SYNTH_ERROR);
    copy = r;
    CHECK(receive(&copy, "{\"type\":\"response.audio_transcript.done\",\"response_id\":\"a\","
                         "\"transcript\":\"在呀，今天过得好吗\"}") == QR_SYNTH_ERROR);
    CHECK(receive(&r, "{\"type\":\"response.audio_transcript.done\",\"response_id\":\"a\","
                      "\"transcript\":\"在呀！\"}") == QR_SYNTH_MORE);
    copy = r;
    CHECK(receive(&copy, "{\"type\":\"response.content_part.done\",\"response_id\":\"a\","
                         "\"part\":{\"transcript\":\"在呀，你好\"}}") == QR_SYNTH_ERROR);
    copy = r;
    CHECK(receive(&copy, "{\"type\":\"response.output_item.done\",\"response_id\":\"a\","
                         "\"item\":{\"type\":\"function_call\",\"content\":[]}}") == QR_SYNTH_ERROR);
    copy = r;
    CHECK(receive(&copy, "{\"type\":\"response.done\",\"response\":{\"id\":\"a\","
                         "\"status\":\"incomplete\"}}") == QR_SYNTH_ERROR);
    copy = r;
    CHECK(receive(&copy, "{\"type\":\"response.done\",\"response\":{\"id\":\"b\","
                         "\"status\":\"completed\"}}") == QR_SYNTH_ERROR);
    copy = r;
    CHECK(receive(&copy, "{\"type\":\"response.done\",\"response\":{\"id\":\"a\",\"status\":\"completed\","
                         "\"output\":[{\"content\":[{\"transcript\":\"在呀，还需要什么\"}]}]}}") == QR_SYNTH_ERROR);
    CHECK(receive(&r, complete) == QR_SYNTH_DONE);
    CHECK(receive(&r, complete) == QR_SYNTH_ERROR);
    printf("synth: %u/%u checks PASS\n", checks, checks);
    return 0;
}
