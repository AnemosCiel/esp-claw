// SPDX-License-Identifier: Apache-2.0
#include "io.h"

#include <stddef.h>
#include <string.h>
#include <strings.h>

// J0 is the next durable intent; J1 remains the last durable commit until
// the switch is checked. Either slot suffices during a torn sector rewrite.
// The two records of a completed generation describe exactly the same edit.
enum { MISSING, LIVE, TOMBSTONE };
enum { PREPARE, COMMIT };
typedef struct {
    uint32_t kind;
    ds_sum_t sum;
} image_t;

typedef struct {
    uint64_t seq, revision;
    image_t previous, next;
    uint32_t flags, reserved;
    char rel[DS_NAME_CAP];
} edit_t;

typedef struct {
    char magic[4];
    uint32_t phase;
    edit_t edit;
    uint8_t pad[DS_JOURNAL_SIZE - sizeof(edit_t) - 12];
    uint32_t crc;
} page_t;

_Static_assert(sizeof(page_t) == DS_JOURNAL_SIZE && offsetof(page_t, crc) == 4092,
               "journal layout changed");
_Static_assert(sizeof(edit_t) == 144, "journal encoding must be fixed across native ABIs");

typedef struct {
    char live[DS_PATH_CAP], tomb[DS_PATH_CAP], pending[DS_PATH_CAP], backup[DS_PATH_CAP];
} paths_t;

static const char *const slots[] = {"state/j0.bin", "state/j1.bin"};
static const char *const markers[] = {"state/seed.ok", "state/qrp1.ok"};
static const char *const tokens[] = {"SEED1\n", "QRP11\n"};
static const char tomb[] = "DELETED1\n";
static uint64_t last_seq;
static uint32_t known_flags;

bool ds_stem_valid(const char *name, size_t n)
{
    if (!n || n > DATA_SCRIPT_MAX) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
            !(c >= '0' && c <= '9') && c != '_') return false;
    }
    if (n == 3 && (!strncasecmp(name, "con", 3) || !strncasecmp(name, "prn", 3) ||
                   !strncasecmp(name, "nul", 3) || !strncasecmp(name, "aux", 3))) return false;
    return !(n == 4 && name[3] >= '0' && name[3] <= '9' &&
             (!strncasecmp(name, "com", 3) || !strncasecmp(name, "lpt", 3)));
}

static bool matches(const char *rel, const char *prefix, const char *suffix)
{
    size_t n = strlen(rel), a = strlen(prefix), b = strlen(suffix);
    return n > a + b && !strncmp(rel, prefix, a) && !strcmp(rel + n - b, suffix) &&
           ds_stem_valid(rel + a, n - a - b);
}

bool ds_public_path(const char *rel)
{
    if (!rel) return false;
    for (size_t n = 0; rel[n]; ++n) {
        if (n == DS_NAME_CAP - 1) return false;
    }
    return !strcmp(rel, "profile/people.json") ||
           matches(rel, "scripts/", ".lua") ||
           matches(rel, "scripts/lib/", "/init.lua") ||
           matches(rel, "skills/", ".json");
}

// Internal KV domain names hex-encode every byte, including case. A FAT
// case-insensitive lookup must not conflate two distinct script identities.
static bool valid_path(const char *rel)
{
    if (ds_public_path(rel) || !strcmp(rel, markers[0]) || !strcmp(rel, markers[1])) return true;
    size_t n = strlen(rel);
    if (n < 11 || n > 9 + 2 * DATA_SCRIPT_MAX || (n - 9) % 2 ||
        strncmp(rel, "kv/", 3) || rel[3] < '0' || rel[3] > '3' || rel[4] != '_' ||
        strcmp(rel + n - 4, ".bin")) return false;
    for (size_t i = 5; i < n - 4; ++i) {
        char c = rel[i];
        if (!(c >= 'a' && c <= 'f') && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

static data_status_t paths_for(const char *rel, paths_t *paths, bool create)
{
    if (!valid_path(rel)) return DATA_INVALID;
    DS_TRY(ds_path(rel, paths->live, create));
    // Root and relative name bounds are checked in ds_path and valid_path.
    strcpy(paths->tomb, paths->live);
    strcat(paths->tomb, ".del");
    strcpy(paths->pending, paths->live);
    strcat(paths->pending, ".new");
    strcpy(paths->backup, paths->live);
    strcat(paths->backup, ".bak");
    return DATA_OK;
}

static bool same_sum(ds_sum_t a, ds_sum_t b)
{
    return a.size == b.size && a.crc == b.crc;
}

static bool same_image(image_t a, image_t b)
{
    return a.kind == b.kind && same_sum(a.sum, b.sum);
}

static ds_sum_t digest(const void *data, size_t len)
{
    return (ds_sum_t){(uint32_t)len, ds_crc32(data, len)};
}

static bool valid_image(image_t image)
{
    if (image.kind == TOMBSTONE) return same_sum(image.sum, digest(tomb, sizeof(tomb) - 1));
    if (image.kind == MISSING) return !image.sum.size && !image.sum.crc;
    return image.kind == LIVE && image.sum.size <= DATA_FILE_MAX;
}

static const char *target(const paths_t *paths, uint32_t kind)
{
    return kind == TOMBSTONE ? paths->tomb : paths->live;
}

static data_status_t inspect(const paths_t *paths, image_t *image)
{
    bool live, deleted;
    ds_sum_t payload, mark;
    DS_TRY(ds_file_sum(paths->live, &payload, &live));
    DS_TRY(ds_file_sum(paths->tomb, &mark, &deleted));
    *image = (image_t){deleted ? TOMBSTONE : live ? LIVE : MISSING, deleted ? mark : payload};
    return (live && deleted) || !valid_image(*image) ? ds_fault("data_conflict") : DATA_OK;
}

data_status_t ds_read(const char *rel, void *buf, size_t cap, size_t *len)
{
    paths_t paths;
    DS_TRY(paths_for(rel, &paths, false));
    if (ds_type(paths.backup) != DS_ABSENT) return ds_fault("unexpected_backup");
    if (ds_type(paths.tomb) != DS_ABSENT) {
        image_t image;
        DS_TRY(inspect(&paths, &image));
        return DATA_NOT_FOUND;
    }
    return ds_file_read(paths.live, buf, cap, len);
}

static bool valid_edit(const edit_t *edit)
{
    if (!edit->seq || edit->reserved || (edit->flags & ~3u) ||
        !memchr(edit->rel, 0, sizeof(edit->rel)) || !valid_path(edit->rel) ||
        !valid_image(edit->previous) || !valid_image(edit->next) || !edit->next.sum.size) {
        return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!strcmp(edit->rel, markers[i])) {
            return edit->previous.kind == MISSING && edit->next.kind == LIVE &&
                   (edit->flags & (1u << i)) && edit->revision == 1 &&
                   same_sum(edit->next.sum, digest(tokens[i], strlen(tokens[i])));
        }
    }
    if (!ds_public_path(edit->rel)) return edit->next.kind == LIVE; // KV
    return edit->next.kind == LIVE || edit->previous.kind == LIVE;
}

static data_status_t record(const edit_t *edit, unsigned phase)
{
    char path[DS_PATH_CAP];
    DS_TRY(ds_path(slots[phase], path, false));
    page_t *page = ds_alloc(sizeof(*page));
    if (!page) return DATA_BUSY;
    memcpy(page->magic, "DSJ1", 4);
    page->phase = phase;
    page->edit = *edit;
    page->crc = ds_crc32(page, offsetof(page_t, crc));
    uint32_t expected = page->crc;
    data_status_t rc;
#ifdef DATA_STORE_TEST
    // Synthesize a torn sector in the only inactive slot. Keep the untouched
    // suffix and previous CRC on disk, as would a failed partial overwrite.
    rc = DS_CUT(phase == PREPARE ? "prepare_torn" : "commit_torn");
    if (rc != DATA_OK) {
        (void)ds_file_write(path, page, 128, false);
        ds_free(page, sizeof(*page));
        return rc;
    }
#endif
    rc = ds_file_write(path, page, sizeof(*page), false);
    if (rc == DATA_OK) rc = DS_CUT(phase == PREPARE ? "prepare_sync" : "commit_sync");
    if (rc == DATA_OK) {
        size_t n;
        rc = ds_file_read(path, page, sizeof(*page), &n);
        if (rc == DATA_OK && (n != sizeof(*page) || page->crc != expected ||
                              page->crc != ds_crc32(page, offsetof(page_t, crc)) ||
                              memcmp(&page->edit, edit, sizeof(*edit)))) rc = DATA_IO;
    }
    ds_free(page, sizeof(*page));
    return rc;
}

// Replay only when each observed file has a matching role. Never replace
// unknown bytes, infer a missing file from an I/O error or resurrect an old
// backup after a committed delete. A later interrupted staging write may
// legitimately leave a .new beside the last COMMIT; it was never published.
static data_status_t finish(const edit_t *edit, const paths_t *paths, bool committed)
{
    image_t current;
    ds_sum_t backup;
    bool backed;
    DS_TRY(inspect(paths, &current));
    DS_TRY(ds_file_sum(paths->backup, &backup, &backed));
    if (backed && (edit->previous.kind == MISSING || !same_sum(backup, edit->previous.sum))) {
        return ds_fault("backup_conflict");
    }
    ds_sum_t pending;
    bool staged;
    DS_TRY(ds_file_sum(paths->pending, &pending, &staged));
    // A new edit can only begin after the previous backup was removed.
    if (committed && backed && staged) return ds_fault("stage_conflict");
    if (!committed && staged) {
        if (!same_sum(pending, edit->next.sum)) return ds_fault("stage_conflict");
        if (current.kind != MISSING) {
            if (backed || !same_image(current, edit->previous)) {
                return ds_fault("original_conflict");
            }
            DS_TRY(ds_move(target(paths, current.kind), paths->backup));
            backed = true;
            DS_TRY(DS_CUT("after_backup"));
        } else if (!backed && edit->previous.kind != MISSING) {
            return ds_fault("original_missing");
        }
        DS_TRY(ds_move(paths->pending, target(paths, edit->next.kind)));
        DS_TRY(DS_CUT("after_publish"));
        DS_TRY(inspect(paths, &current));
    }
    if (!same_image(current, edit->next)) return ds_fault("published_conflict");
    if (!committed) {
        DS_TRY(DS_CUT("after_verify"));
        DS_TRY(record(edit, COMMIT));
        DS_TRY(DS_CUT("after_commit"));
    }
    if (backed) {
        DS_TRY(ds_unlink(paths->backup));
        DS_TRY(DS_CUT("after_cleanup"));
    }
    last_seq = edit->seq;
    known_flags = edit->flags;
    return DATA_OK;
}

static data_status_t marker_bits(uint32_t *flags)
{
    *flags = 0;
    for (unsigned i = 0; i < 2; ++i) {
        char value[8];
        size_t n;
        paths_t paths;
        DS_TRY(paths_for(markers[i], &paths, false));
        if (ds_type(paths.tomb) != DS_ABSENT || ds_type(paths.backup) != DS_ABSENT) {
            return ds_fault("marker_invalid");
        }
        data_status_t rc = ds_file_read(paths.live, value, sizeof(value), &n);
        if (rc == DATA_NOT_FOUND) continue;
        if (rc != DATA_OK || n != strlen(tokens[i]) || memcmp(value, tokens[i], n)) {
            return ds_fault("marker_invalid");
        }
        *flags |= 1u << i;
    }
    return DATA_OK;
}

data_status_t ds_marker(data_marker_t marker, bool set, bool *done)
{
    uint32_t bits;
    DS_TRY(marker_bits(&bits));
    if (bits != known_flags) return ds_fault("marker_conflict");
    bool present = (bits & (1u << marker)) != 0;
    if (set && !present) {
        DS_TRY(ds_update(markers[marker], tokens[marker], strlen(tokens[marker]), 1,
                         true, false, (ds_guard_t){0}));
        present = true;
    }
    *done = present;
    return DATA_OK;
}

data_status_t ds_update(const char *rel, const void *buf, size_t len, uint64_t revision,
                        bool create_only, bool deleting, ds_guard_t guard)
{
    if (last_seq == UINT64_MAX) return ds_fault("sequence_exhausted");
    if (!ds_active(guard)) return DATA_CANCELLED;
    paths_t paths;
    DS_TRY(paths_for(rel, &paths, !deleting));
    if (ds_type(paths.backup) != DS_ABSENT) return ds_fault("unexpected_backup");
    edit_t edit = {.seq = last_seq + 1, .revision = revision, .flags = known_flags};
    strcpy(edit.rel, rel);
    DS_TRY(inspect(&paths, &edit.previous));
    if (create_only && edit.previous.kind != MISSING) return DATA_EXISTS;
    if (deleting) {
        if (edit.previous.kind != LIVE) return DATA_NOT_FOUND;
        buf = tomb;
        len = sizeof(tomb) - 1;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!strcmp(rel, markers[i])) edit.flags |= 1u << i;
    }
    edit.next = (image_t){deleting ? TOMBSTONE : LIVE, digest(buf, len)};
    // A .new without an outstanding PREPARE is an abandoned, unpublished
    // staging file. No customer path may use the reserved staging suffix.
    if (ds_type(paths.pending) != DS_ABSENT) DS_TRY(ds_unlink(paths.pending));
    DS_TRY(DS_CUT("before_data"));
    data_status_t rc = ds_file_write(paths.pending, buf, len, true);
    if (rc != DATA_OK) {
        // A known space failure can release its partial staging allocation.
        // Do not attempt further mutation on a device reporting an I/O fault.
        if (rc == DATA_FULL && ds_type(paths.pending) == DS_REGULAR) (void)ds_unlink(paths.pending);
        return rc;
    }
    DS_TRY(DS_CUT("after_data"));
    if (!ds_active(guard)) {
        DS_TRY(ds_unlink(paths.pending));
        return DATA_CANCELLED;
    }
    // Once J0 may have reached media, the current boot must not reuse it
    // after any error. A reboot verifies the durable side before proceeding.
    rc = record(&edit, PREPARE);
    if (rc == DATA_OK) rc = DS_CUT("after_prepare");
    if (rc == DATA_OK) rc = finish(&edit, &paths, false);
    if (rc != DATA_OK && rc != DATA_READ_ONLY) {
        ds_fault(rc == DATA_FULL ? "transaction_full" : "transaction_pending");
    }
    return rc;
}

typedef enum { ABSENT_SLOT, ZERO_SLOT, VALID_SLOT, TORN_SLOT, SHORT_ZERO_SLOT } slot_state_t;
typedef struct {
    slot_state_t state;
    edit_t edit;
} slot_t;

static data_status_t read_slot(unsigned index, slot_t *out, page_t *page)
{
    char path[DS_PATH_CAP];
    DS_TRY(ds_path(slots[index], path, false));
    size_t n;
    data_status_t rc = ds_file_read(path, page, sizeof(*page), &n);
    if (rc == DATA_NOT_FOUND) {
        out->state = ABSENT_SLOT;
        return DATA_OK;
    }
    if (rc != DATA_OK) return ds_fault("journal_read");
    size_t i = 0;
    while (i < n && ((const uint8_t *)page)[i] == 0) ++i;
    if (i == n) {
        out->state = n == sizeof(*page) ? ZERO_SLOT : SHORT_ZERO_SLOT;
    } else if (n != sizeof(*page)) {
        return ds_fault("journal_size");
    } else if (page->crc != ds_crc32(page, offsetof(page_t, crc))) {
        out->state = TORN_SLOT;
    } else if (memcmp(page->magic, "DSJ1", 4) || page->phase != index || !valid_edit(&page->edit)) {
        return ds_fault("journal_format");
    } else {
        out->state = VALID_SLOT;
        out->edit = page->edit;
    }
    return DATA_OK;
}

static bool incomplete(slot_state_t state)
{
    return state == ABSENT_SLOT || state == SHORT_ZERO_SLOT;
}

// Recognize an existing legacy volume (no state directory) and resume an
// interrupted *initial* all-zero allocation only. Never reconstruct missing
// journals around existing migrated data, marker files or a live record.
static data_status_t allocate_slots(slot_t *pair, page_t *page)
{
    for (unsigned i = 0; i < 2; ++i) {
        if (pair[i].state != ZERO_SLOT && !incomplete(pair[i].state)) {
            return ds_fault("journal_missing");
        }
    }
    const char *const evidence[] = {"profile", "kv"};
    for (size_t i = 0; i < sizeof(evidence) / sizeof(*evidence); ++i) {
        char path[DS_PATH_CAP];
        data_status_t rc = ds_path(evidence[i], path, false);
        if (rc == DATA_NOT_FOUND) continue;
        if (rc != DATA_OK || ds_type(path) != DS_ABSENT) return ds_fault("journal_missing");
    }
    for (unsigned i = 0; i < 2; ++i) {
        paths_t paths;
        data_status_t rc = paths_for(markers[i], &paths, false);
        if (rc == DATA_NOT_FOUND) continue;
        if (rc != DATA_OK || ds_type(paths.live) != DS_ABSENT ||
            ds_type(paths.pending) != DS_ABSENT || ds_type(paths.tomb) != DS_ABSENT ||
            ds_type(paths.backup) != DS_ABSENT) return ds_fault("journal_missing");
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (pair[i].state == ZERO_SLOT) continue;
        char path[DS_PATH_CAP];
        DS_TRY(ds_path(slots[i], path, true));
        memset(page, 0, sizeof(*page));
        DS_TRY(ds_file_write(path, page, sizeof(*page), pair[i].state == ABSENT_SLOT));
        DS_TRY(DS_CUT(i == PREPARE ? "allocate_j0" : "allocate_j1"));
        DS_TRY(read_slot(i, &pair[i], page));
        if (pair[i].state != ZERO_SLOT) return ds_fault("journal_allocate");
    }
    return DATA_OK;
}

static data_status_t load_slots(slot_t *pair, page_t *page)
{
    char dir[DS_PATH_CAP];
    DS_TRY(ds_path("state", dir, false));
    if (ds_type(dir) != DS_ABSENT) {
        if (ds_type(dir) != DS_DIRECTORY) return ds_fault("journal_directory");
        for (unsigned i = 0; i < 2; ++i) DS_TRY(read_slot(i, &pair[i], page));
    }
    if (incomplete(pair[0].state) || incomplete(pair[1].state)) {
        return allocate_slots(pair, page);
    }
    return DATA_OK;
}

data_status_t ds_recover(void)
{
    last_seq = 0;
    known_flags = 0;
    slot_t pair[2] = {0};
    page_t *page = ds_alloc(sizeof(*page));
    if (!page) return DATA_BUSY;
    data_status_t rc = load_slots(pair, page);
    ds_free(page, sizeof(*page));
    if (rc != DATA_OK) return rc;
    const slot_t *intent = &pair[PREPARE], *commit = &pair[COMMIT];
    if (intent->state == ZERO_SLOT && commit->state == ZERO_SLOT) {
        // Only an uninitialized legacy journal or the explicitly marked
        // factory image is legal here. A migrated profile is not fresh DATA.
        DS_TRY(marker_bits(&known_flags));
        if (known_flags & (1u << DATA_QRP1_DONE)) return ds_fault("migration_missing_journal");
        paths_t paths;
        rc = paths_for("profile/people.json", &paths, false);
        if (rc == DATA_NOT_FOUND) return DATA_OK;
        if (rc != DATA_OK || ds_type(paths.live) != DS_ABSENT ||
            ds_type(paths.tomb) != DS_ABSENT || ds_type(paths.backup) != DS_ABSENT) {
            return ds_fault("profile_missing_journal");
        }
        return DATA_OK;
    }
    const edit_t *chosen;
    bool committed = commit->state == VALID_SLOT;
    if (intent->state == VALID_SLOT) {
        chosen = &intent->edit;
        if (committed) {
            const edit_t *prev = &commit->edit;
            if (chosen->seq == prev->seq) {
                if (memcmp(chosen, prev, sizeof(*chosen))) return ds_fault("journal_diverged");
            } else {
                if (chosen->seq <= prev->seq || chosen->seq - prev->seq != 1 ||
                    (chosen->flags & prev->flags) != prev->flags) return ds_fault("journal_order");
                committed = false;
            }
        }
    } else if (committed) {
        chosen = &commit->edit;
    } else {
        return ds_fault("journal_corrupt");
    }
    // A broken unrelated marker makes even a well-formed intent ambiguous.
    // Check it before renaming or removing anything during recovery. An
    // outstanding marker creation alone may still lack its own live file.
    uint32_t flags;
    DS_TRY(marker_bits(&flags));
    uint32_t creating = 0;
    if (!committed) {
        for (unsigned i = 0; i < 2; ++i) {
            if (!strcmp(chosen->rel, markers[i])) creating = 1u << i;
        }
    }
    if ((flags | creating) != chosen->flags) return ds_fault("marker_conflict");
    paths_t paths;
    DS_TRY(paths_for(chosen->rel, &paths, false));
    return finish(chosen, &paths, committed);
}
