// SPDX-License-Identifier: Apache-2.0
// A single control session over an in-memory registry, no filesystem or board.
#include "engine.h"
#include "realtime_lua_commands.h"
#include "skill_registry.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    skill_kind_t kind;
    skill_entry_t info;
    unsigned char bytes[QR_SCRIPT_MAX];
} file_t;

static file_t files[32] = {
    {SKILL_LIB, {"Legacy", 1, 3, 0x352441c2}, "abc"},
};
static size_t total = 1;
static uint64_t revision = UINT64_C(9007199254740992);
static uint32_t phase;

uint32_t engine_epoch(void)
{
    return phase;
}

bool engine_epoch_valid(uint32_t epoch)
{
    return epoch && !(epoch & 1) && epoch == phase;
}

static const char *forbidden_workspace(const char **root)
{
    (void)root;
    abort();
}

static file_t *lookup(skill_kind_t kind, const char *name)
{
    for (size_t i = 0; i < total; ++i) {
        if (files[i].kind == kind && !strcasecmp(name, files[i].info.name)) return &files[i];
    }
    return NULL;
}

const char *skill_registry_list(skill_kind_t kind, size_t cursor, uint64_t expected_rev,
                                skill_entry_t *entries, size_t cap, size_t *count,
                                size_t *next, uint64_t *rev)
{
    assert(cap == 12);
    if (expected_rev && expected_rev != revision) return "rev_conflict";
    *count = *next = 0;
    *rev = revision;
    size_t seen = 0;
    for (size_t i = 0; i < total; ++i) {
        if (files[i].kind != kind || !files[i].info.rev) continue;
        if (seen++ < cursor) continue;
        if (*count == cap) {
            *next = cursor + *count;
            break;
        }
        entries[(*count)++] = files[i].info;
    }
    return seen < cursor ? "invalid_cursor" : NULL;
}

const char *skill_registry_read(skill_kind_t kind, const char *name, uint64_t expected_rev,
                                void *buf, size_t cap, skill_entry_t *info)
{
    file_t *file = lookup(kind, name);
    if (!file || !file->info.rev) return "not_found";
    if (expected_rev && expected_rev != file->info.rev) return "rev_conflict";
    assert((!buf && !cap && !expected_rev) || (buf && cap >= file->info.size && expected_rev));
    *info = file->info;
    if (buf) memcpy(buf, file->bytes, file->info.size);
    if (!strcmp(name, "interrupt")) phase++;
    return NULL;
}

static uint32_t crc32(const unsigned char *p, size_t n)
{
    uint32_t crc = UINT32_MAX;
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) * 0xedb88320u);
    }
    return ~crc;
}

const char *skill_registry_apply(const skill_edit_t *edits, size_t count,
                                 uint32_t epoch, uint64_t *new_rev)
{
    assert(engine_epoch_valid(epoch));
    assert(count == 1 || (count == 2 && edits[0].kind == SKILL_SCRIPT &&
           edits[1].kind == SKILL_MANIFEST && !strcmp(edits[0].name, edits[1].name) &&
           edits[0].deleting == edits[1].deleting));
    if (!strcmp(edits[0].name, "cancel")) {
        phase++;
        return "stopped";
    }
    for (size_t i = 0; i < count; ++i) {
        const skill_edit_t *e = &edits[i];
        file_t *f = lookup(e->kind, e->name);
        if (f && strcmp(e->name, f->info.name)) return "invalid_name";
        if (e->expected_rev != (f ? f->info.rev : 0)) return "rev_conflict";
        if (e->deleting) {
            assert(!e->data && !e->size && e->expected_rev);
            if (e->kind == SKILL_LIB && !strcmp(e->name, "in_use")) return "library_in_use";
            file_t *manifest = lookup(SKILL_MANIFEST, e->name);
            if (e->kind == SKILL_SCRIPT && count == 1 && manifest && manifest->info.rev)
                return "paired_revision_required";
        } else {
            assert(e->data && e->size && e->size <= QR_SCRIPT_MAX);
            if (e->kind == SKILL_MANIFEST) assert(e->size <= SKILL_MANIFEST_MAX_BYTES);
        }
    }
    *new_rev = ++revision;
    for (size_t i = 0; i < count; ++i) {
        const skill_edit_t *e = &edits[i];
        file_t *f = lookup(e->kind, e->name);
        if (!f) {
            assert(total < sizeof(files) / sizeof(files[0]));
            f = &files[total++];
            f->kind = e->kind;
            strcpy(f->info.name, e->name);
        }
        f->info.rev = e->deleting ? 0 : revision;
        f->info.size = e->size;
        if (!e->deleting) {
            memcpy(f->bytes, e->data, e->size);
            f->info.crc32 = crc32(f->bytes, e->size);
        }
    }
    if (!strcmp(edits[0].name, "late_stop")) phase++;
    return NULL;
}

int main(void)
{
    static lua_upload_t upload, empty;
    char input[4096], output[8193];
    while (fgets(input, sizeof(input), stdin)) {
        input[strcspn(input, "\r\n")] = 0;
        unsigned live, epoch, cap;
        int start = 0;
        assert(sscanf(input, "%u %u %u%n", &live, &epoch, &cap, &start) == 3);
        assert(input[start] == ' ' && cap < sizeof(output));
        phase = live;
        char *line = input + start + 1;
        memset(output, '#', sizeof(output));
        const char *err = epoch == UINT32_MAX
            ? lua_command(&upload, line, forbidden_workspace, output, cap)
            : lua_command_at(epoch, &upload, line, NULL, output, cap);
        assert(output[cap] == '#');
        if (err) {
            assert((!cap || !output[0]) && !memcmp(&upload, &empty, sizeof(upload)));
            printf("{\"error\":\"%s\"}\n", err);
        } else {
            assert(memchr(output, 0, cap));
            puts(output);
        }
        fflush(stdout);
    }
    return 0;
}
