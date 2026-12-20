// SPDX-License-Identifier: Apache-2.0
#include "qr_tool_action.h"

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdio.h>
#include <string.h>
#include "qr_volume.h"
#include "s31_json.h"

static bool memory(qr_memory_request_t *req, const cJSON *object)
{
    const char *op = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, "op"));
    if (!op) return false;
    if (!strcmp(op, "add")) req->op = QR_MEMORY_ADD;
    else if (!strcmp(op, "update")) req->op = QR_MEMORY_UPDATE;
    else if (!strcmp(op, "delete")) req->op = QR_MEMORY_DELETE;
    else return false;

    if (req->op != QR_MEMORY_ADD) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, "id"));
        if (!id || strlen(id) != sizeof(req->id) - 1 ||
            strspn(id, "0123456789abcdef") != sizeof(req->id) - 1) return false;
        strcpy(req->id, id);
    }
    if (req->op != QR_MEMORY_DELETE) {
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, "text"));
        if (!text || !*text || strlen(text) >= sizeof(req->text)) return false;
        strcpy(req->text, text);
    }
    return cJSON_GetArraySize(object) == (req->op == QR_MEMORY_UPDATE ? 3 : 2);
}

static bool volume(qr_tool_action_t *out, const cJSON *object)
{
    const cJSON *level = cJSON_GetObjectItemCaseSensitive(object, "level");
    const cJSON *muted = cJSON_GetObjectItemCaseSensitive(object, "muted");
    if ((!level && !muted) || cJSON_GetArraySize(object) != !!level + !!muted ||
        (level && (!cJSON_IsNumber(level) || level->valuedouble > 100)) ||
        (muted && !cJSON_IsBool(muted))) return false;
    out->level = level ? level->valueint : -1;
    out->muted = muted ? !!cJSON_IsTrue(muted) : -1;
    return true;
}

bool qr_action_parse(qr_tool_action_t *out, const char *name, const char *args)
{
    *out = (qr_tool_action_t){0};
    if (name && !strcmp(name, "memory_manage")) out->type = QR_ACTION_MEMORY;
    else if (name && !strcmp(name, "set_volume")) out->type = QR_ACTION_VOLUME;
    else return false;
    if (!args) return false;
    // Strict UTF-8, unique decoded keys, no escaped NUL. Parse original
    // numeric tokens so neither 1e-999 nor 99.999... can become a level.
    cJSON *object = s31_json_parse_uint(args, strlen(args), 1024, 1, 4, NULL);
    bool ok = cJSON_IsObject(object) && (out->type == QR_ACTION_MEMORY ?
              memory(&out->memory, object) : volume(out, object));
    cJSON_Delete(object);
    return ok;
}

bool qr_action_equal(const qr_tool_action_t *a, const qr_tool_action_t *b)
{
    return a->type == b->type && a->level == b->level && a->muted == b->muted &&
           a->memory.op == b->memory.op && !strcmp(a->memory.id, b->memory.id) &&
           !strcmp(a->memory.text, b->memory.text);
}

static unsigned position(const qr_profile_t *p, const qr_memory_request_t *req)
{
    for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
        char id[QR_MEMORY_ID_CAP];
        bool used = qr_memory_id(p, i, id);
        if (req->op == QR_MEMORY_ADD ? !used : used && !strcmp(id, req->id)) return i + 1;
    }
    return 0;
}

// IDs include the revision. Replace the entire positional map without
// ever echoing a private memory or packing holes left by deletion.
static bool mapping(const qr_profile_t *p, unsigned changed, char *result, size_t cap)
{
    int n = snprintf(result, cap, "{\"ok\":true,\"changed_position\":%u,\"replace_ids\":[", changed);
    if (n < 0 || (size_t)n >= cap) return false;
    size_t used = (size_t)n;
    for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
        char id[QR_MEMORY_ID_CAP];
        bool occupied = qr_memory_id(p, i, id);
        n = snprintf(result + used, cap - used, "%s%s%s%s", i ? "," : "", occupied ? "\"" : "",
                     occupied ? id : "null", occupied ? "\"" : "");
        if (n < 0 || (size_t)n >= cap - used) return false;
        used += (size_t)n;
    }
    if (cap - used < 3) return false;
    strcpy(result + used, "]}");
    return true;
}

bool qr_action_run(const qr_tool_action_t *action, qr_action_grant_t grant,
                   bool (*current)(void *), void *ctx, qr_profile_t *profile,
                   char *result, size_t cap)
{
    const char *error = "voice_required";
    if (grant.authorized && current(ctx)) {
        if (action->type == QR_ACTION_VOLUME) {
            error = "volume_unavailable";
            if (qr_volume_set_guarded(action->level, action->muted, current, ctx)) {
                qr_volume_state_t now = qr_volume_get();
                snprintf(result, cap, "{\"ok\":true,\"level\":%u,\"muted\":%s,\"saved\":%s}",
                         (unsigned)now.level, now.muted ? "true" : "false", now.saved ? "true" : "false");
                return false;
            }
        } else if (action->type == QR_ACTION_MEMORY && grant.slot && grant.slot <= QR_PROFILE_COUNT &&
                   profile->active == grant.slot && profile->revision == grant.revision) {
            unsigned changed = position(profile, &action->memory);
            qr_profile_result_t status = changed ? qr_memory_mutate(grant.slot, grant.revision,
                &action->memory, current, ctx, profile) : QR_PROFILE_INVALID;
            if (status == QR_PROFILE_OK && profile->active == grant.slot &&
                profile->revision > grant.revision && mapping(profile, changed, result, cap)) return true;
            error = status == QR_PROFILE_CONFLICT ? "profile_conflict" :
                    status == QR_PROFILE_INVALID ? "memory_invalid" : "memory_unavailable";
        }
    }
    snprintf(result, cap, "{\"ok\":false,\"error\":\"%s\"}", error);
    return false;
}
#endif
