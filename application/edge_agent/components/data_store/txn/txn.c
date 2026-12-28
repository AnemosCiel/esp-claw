// SPDX-License-Identifier: Apache-2.0
#include "catalog.h"

#include <inttypes.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#ifdef ESP_PLATFORM
#include "esp_system.h"
#endif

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
    edit_t edit;
    uint8_t reserved[sizeof(edit_t)]; // Keep the on-device index offset fixed.
    ds_catalog_index_t index;
} journal_t;

typedef struct {
    char magic[4];
    uint32_t phase;
    journal_t journal;
    uint8_t pad[DS_JOURNAL_SIZE - sizeof(journal_t) - 12];
    uint32_t crc;
} page_t;

_Static_assert(sizeof(page_t) == DS_JOURNAL_SIZE && offsetof(page_t, crc) == 4092,
               "journal layout changed");
_Static_assert(sizeof(edit_t) == 144, "journal encoding must be fixed across native ABIs");

typedef struct {
    char live[DS_PATH_CAP], tomb[DS_PATH_CAP], pending[DS_PATH_CAP], backup[DS_PATH_CAP];
} paths_t;

// f_sync rewrites the containing directory even for a fixed-size overwrite.
// Keep both that directory and the journal payload independent per phase.
static const char *const slots[] = {"state/s0/j0.bin", "state/s1/j1.bin"};
static const char *const legacy[] = {"state/j0.bin", "state/j1.bin"};
static const char *const markers[] = {"state/seed.ok", "state/qrp1.ok"};
static const char *const tokens[] = {"SEED1\n", "QRP11\n"};
static const char tomb[] = DS_TOMBSTONE;
static uint64_t last_seq;
static uint32_t known_flags;
static bool have_baseline;
static ds_catalog_index_t *current_index;

const ds_catalog_index_t *ds_catalog_current(void)
{
    return current_index;
}

bool ds_stem_valid(const char *name, size_t n)
{
    if (!n || n > DATA_SCRIPT_MAX) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
            !(c >= '0' && c <= '9') && c != '_') return false;
    }
    return true;
}

static bool matches(const char *rel, const char *prefix, const char *suffix)
{
    size_t n = strlen(rel), a = strlen(prefix), b = strlen(suffix);
    if (n <= a + b || n > a + b + DATA_SCRIPT_MAX || strncmp(rel, prefix, a) ||
        strcmp(rel + n - b, suffix) || rel[a] < 'a' || rel[a] > 'z') return false;
    return strspn(rel + a, "abcdefghijklmnopqrstuvwxyz_0123456789") == n - a - b;
}

bool ds_public_path(const char *rel)
{
    if (!rel) return false;
    for (size_t n = 0; rel[n]; ++n) {
        if (n == DS_NAME_CAP - 1) return false;
    }
    return !strcmp(rel, "profile/people.json") ||
#if defined(S31_WAVE4) && S31_WAVE4 == 1
           !strcmp(rel, "profile/volume.json") ||
#endif
           matches(rel, "", ".lua") ||
           matches(rel, "Library/", ".lua");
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
    if (ds_catalog_path(rel)) DS_TRY(ds_catalog_check(rel));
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

// The journal index stores stems, but a pending edit also carries its old
// path. Translate it only after the page CRC has passed, before replay.
static bool valid_journal(journal_t *journal)
{
    char *rel = journal->edit.rel;
    if (!memchr(rel, 0, sizeof(journal->edit.rel))) return false;
    if (matches(rel, "scripts/", ".lua")) {
        memmove(rel, rel + 8, strlen(rel + 8) + 1);
    } else if (matches(rel, "lib/", ".lua")) {
        memmove(rel + 8, rel + 4, strlen(rel + 4) + 1);
        memcpy(rel, "Library/", 8);
    }
    return valid_edit(&journal->edit) && ds_catalog_valid(&journal->index);
}

static const char *magic(const journal_t *journal)
{
    return journal->index.format == 2 ? "DSJ2" : "DSJ1";
}

static data_status_t record(const journal_t *journal, unsigned phase)
{
    char path[DS_PATH_CAP];
    DS_TRY(ds_path(slots[phase], path, false));
    page_t *page = ds_alloc(sizeof(*page));
    if (!page) return DATA_BUSY;
    // A virgin volume has no previous COMMIT to survive a torn first
    // PREPARE. Only an actual first catalog write installs this empty J1.
    memcpy(page->magic, journal ? magic(journal) : "DSB2", 4);
    page->phase = phase;
    if (journal) page->journal = *journal;
    else page->journal.edit.flags = known_flags;
    page->crc = ds_crc32(page, offsetof(page_t, crc));
    uint32_t expected = page->crc;
    data_status_t rc;
#ifdef DATA_STORE_TEST
    // Synthesize a torn sector in the only inactive slot. Keep the untouched
    // suffix and previous CRC on disk, as would a failed partial overwrite.
    rc = DS_CUT(!journal ? "baseline_torn" : phase == PREPARE ? "prepare_torn" : "commit_torn");
    if (rc != DATA_OK) {
        (void)ds_file_write(path, page, 128, false);
        ds_free(page, sizeof(*page));
        return rc;
    }
#endif
    rc = ds_file_write(path, page, sizeof(*page), false);
    if (rc == DATA_OK) {
        rc = DS_CUT(!journal ? "baseline_sync" : phase == PREPARE ? "prepare_sync" : "commit_sync");
    }
    if (rc == DATA_OK) {
        size_t n;
        rc = ds_file_read(path, page, sizeof(*page), &n);
        if (rc == DATA_OK && (n != sizeof(*page) || page->crc != expected ||
                              page->crc != ds_crc32(page, offsetof(page_t, crc)) ||
                              (journal && memcmp(&page->journal, journal, sizeof(*journal))))) rc = DATA_IO;
    }
    ds_free(page, sizeof(*page));
    return rc;
}

// Replay only when each observed file has a matching role. Never replace
// unknown bytes, infer a missing file from an I/O error or resurrect an old
// backup after a committed delete. A later interrupted staging write may
// legitimately leave a .new beside the last COMMIT; it was never published.
typedef struct {
    paths_t paths;
    image_t current;
    bool backed, staged;
} switch_t;

static data_status_t check_switch(const edit_t *edit, switch_t *state, bool committed)
{
    paths_t *paths = &state->paths;
    DS_TRY(paths_for(edit->rel, paths, false));
    DS_TRY(inspect(paths, &state->current));
    ds_sum_t backup, pending;
    DS_TRY(ds_file_sum(paths->backup, &backup, &state->backed));
    if (state->backed && (edit->previous.kind == MISSING || !same_sum(backup, edit->previous.sum))) {
        return ds_fault("backup_conflict");
    }
    DS_TRY(ds_file_sum(paths->pending, &pending, &state->staged));
    if (committed && state->backed && state->staged) return ds_fault("stage_conflict");
    if (!committed && state->staged) {
        if (!same_sum(pending, edit->next.sum)) return ds_fault("stage_conflict");
        if (state->current.kind != MISSING) {
            if (state->backed || !same_image(state->current, edit->previous)) {
                return ds_fault("original_conflict");
            }
        } else if (!state->backed && edit->previous.kind != MISSING) {
            return ds_fault("original_missing");
        }
    } else if (!same_image(state->current, edit->next)) {
        return ds_fault("published_conflict");
    }
    return DATA_OK;
}

static data_status_t finish(const journal_t *journal, bool committed)
{
    const edit_t *edit = &journal->edit;
    switch_t state;
    DS_TRY(check_switch(edit, &state, committed));
    if (!committed) {
        paths_t *paths = &state.paths;
        image_t current = state.current;
        if (state.staged) {
            if (current.kind != MISSING) {
                DS_TRY(ds_move(target(paths, current.kind), paths->backup));
                state.backed = true;
                DS_TRY(DS_CUT("after_backup"));
            }
            DS_TRY(ds_move(paths->pending, target(paths, edit->next.kind)));
            DS_TRY(DS_CUT("after_publish"));
            DS_TRY(inspect(paths, &current));
            if (!same_image(current, edit->next)) return ds_fault("published_conflict");
        }
        DS_TRY(DS_CUT("after_verify"));
        DS_TRY(record(journal, COMMIT));
        DS_TRY(DS_CUT("after_commit"));
    }
    if (state.backed) DS_TRY(ds_unlink(state.paths.backup));
    last_seq = journal->edit.seq;
    known_flags = journal->edit.flags;
    *current_index = journal->index;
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

typedef struct {
    const data_catalog_edit_t *edit;
    bool create_only;
    ds_guard_t guard;
    ds_catalog_query_t *request;
} batch_t;

static bool active(const batch_t *batch)
{
    const ds_catalog_query_t *q = batch->request;
    return ds_active(batch->guard) && (!q || !q->guard || q->guard(q->ctx));
}

static data_status_t prepare_member(const batch_t *batch,
                                    paths_t *paths, journal_t *journal)
{
    const data_catalog_edit_t *item = batch->edit;
    const char *rel = item->rel;
    edit_t *edit = &journal->edit;
    bool catalog = ds_catalog_path(rel);
    bool deleting = item->deleting;
    if (catalog && !batch->request) DS_TRY(ds_catalog_check(rel));
    DS_TRY(paths_for(rel, paths, !deleting));
    if (ds_type(paths->backup) != DS_ABSENT) return ds_fault("unexpected_backup");
    edit->seq = last_seq + 1;
    edit->revision = batch->request ? batch->request->rev : item->expected_rev;
    edit->flags = known_flags;
    strcpy(edit->rel, rel);
    DS_TRY(inspect(paths, &edit->previous));
    if (batch->create_only && edit->previous.kind != MISSING) return DATA_EXISTS;
    if (deleting && edit->previous.kind != LIVE) return DATA_NOT_FOUND;
    if (batch->request) {
        const data_catalog_entry_t *checked = &batch->request->file;
        if ((edit->previous.kind == LIVE) != (checked->rev != 0) ||
            (checked->rev && (edit->previous.sum.size != checked->size ||
                              edit->previous.sum.crc != checked->crc32))) return DATA_CONFLICT;
    }
    for (unsigned m = 0; m < 2; ++m) {
        if (!strcmp(rel, markers[m])) edit->flags |= 1u << m;
    }
    edit->next = deleting ? (image_t){TOMBSTONE, digest(tomb, sizeof(tomb) - 1)}
                          : (image_t){LIVE, digest(item->data, item->size)};
    if (catalog) {
        DS_TRY(ds_catalog_change(&journal->index, rel, edit->next.sum, deleting,
                                 current_index->rev + 1));
    }
    return DATA_OK;
}

static data_status_t stage(const paths_t *paths, const data_catalog_edit_t *item)
{
    // No outstanding PREPARE exists. Any old .new here is unpublished.
    if (ds_type(paths->pending) != DS_ABSENT) DS_TRY(ds_unlink(paths->pending));
    DS_TRY(DS_CUT("before_data"));
    const void *data = item->deleting ? tomb : item->data;
    size_t len = item->deleting ? sizeof(tomb) - 1 : item->size;
    DS_TRY(ds_file_write(paths->pending, data, len, true));
    DS_TRY(DS_CUT("after_data"));
    return DATA_OK;
}

static data_status_t commit_batch(const batch_t *batch, journal_t *journal)
{
    if (last_seq == UINT64_MAX) return ds_fault("sequence_exhausted");
    if (!active(batch)) return DATA_CANCELLED;
    journal->index = *current_index;
    if (batch->request) journal->index.format = 2;
    paths_t paths;
    DS_TRY(prepare_member(batch, &paths, journal));
    data_status_t rc = stage(&paths, batch->edit);
    if (rc == DATA_OK && batch->request && !last_seq && !have_baseline) {
        rc = record(NULL, COMMIT);
        if (rc != DATA_OK) {
            ds_fault("baseline_pending");
            return rc;
        }
        have_baseline = true;
    }
    if (rc == DATA_OK && !active(batch)) rc = DATA_CANCELLED;
    if (rc != DATA_OK) {
        // Leave media alone after unknown I/O errors. Full and cancelled
        // requests have no durable intent and can release their staging files.
        if (rc == DATA_FULL || rc == DATA_CANCELLED) {
            if (ds_type(paths.pending) == DS_REGULAR) DS_TRY(ds_unlink(paths.pending));
        }
        return rc;
    }
    // Once J0 may have reached media, the current boot must not reuse it
    // after any error. A reboot verifies the durable side before proceeding.
    rc = record(journal, PREPARE);
    if (rc == DATA_OK) rc = DS_CUT("after_prepare");
    if (rc == DATA_OK) rc = finish(journal, false);
    if (rc != DATA_OK && rc != DATA_READ_ONLY) {
        ds_fault(rc == DATA_FULL ? "transaction_full" : "transaction_pending");
    }
    return rc;
}

static data_status_t submit_batch(const batch_t *batch)
{
    journal_t *journal = ds_alloc(sizeof(*journal));
    if (!journal) return DATA_BUSY;
    data_status_t rc = commit_batch(batch, journal);
    ds_free(journal, sizeof(*journal));
    return rc;
}

data_status_t ds_catalog_publish(ds_catalog_query_t *query)
{
    return submit_batch(&(batch_t){.edit = &query->edit, .request = query});
}

data_status_t ds_update(const char *rel, const void *buf, size_t len, uint64_t revision,
                        bool create_only, bool deleting, ds_guard_t guard)
{
    data_catalog_edit_t edit = {rel, buf, len, revision, deleting};
    return submit_batch(&(batch_t){.edit = &edit,
                                   .create_only = create_only, .guard = guard});
}

typedef enum { ABSENT_SLOT, ZERO_SLOT, VALID_SLOT, TORN_SLOT, SHORT_ZERO_SLOT, BASE_SLOT } slot_state_t;
typedef struct {
    slot_state_t state;
    journal_t journal;
} slot_t;

static data_status_t read_slot(const char *rel, unsigned index, slot_t *out, page_t *page)
{
    char path[DS_PATH_CAP];
    data_status_t rc = ds_path(rel, path, false);
    size_t n;
    if (rc == DATA_OK) rc = ds_file_read(path, page, sizeof(*page), &n);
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
        out->state = TORN_SLOT;
    } else if (page->crc != ds_crc32(page, offsetof(page_t, crc))) {
        out->state = TORN_SLOT;
    } else if (!memcmp(page->magic, "DSB2", 4)) {
        uint32_t flags = page->journal.edit.flags;
        if (index != COMMIT || page->phase != COMMIT || (flags & ~1u)) return ds_fault("journal_format");
        page->journal.edit.flags = 0;
        for (size_t offset = offsetof(page_t, journal); offset < offsetof(page_t, crc); ++offset) {
            if (((const uint8_t *)page)[offset]) return ds_fault("journal_format");
        }
        out->state = BASE_SLOT;
        out->journal.edit.flags = flags;
    } else if (memcmp(page->magic, magic(&page->journal), 4) || page->phase != index ||
               !valid_journal(&page->journal)) {
        return ds_fault("journal_format");
    } else {
        out->state = VALID_SLOT;
        out->journal = page->journal;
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
static data_status_t allocate_slots(slot_t *pair, page_t *page, bool legacy_layout)
{
    for (unsigned i = 0; i < 2; ++i) {
        if (pair[i].state != ZERO_SLOT && !incomplete(pair[i].state)) {
            return ds_fault("journal_missing");
        }
    }
    const char *const evidence[] = {"profile", "kv", "state/slots.bin"};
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
    char path[DS_PATH_CAP];
    DS_TRY(ds_path("state/slots.bin", path, true));
    unsigned missing = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (pair[i].state == ABSENT_SLOT) missing |= 1u << i;
        if (pair[i].state != SHORT_ZERO_SLOT) continue;
        DS_TRY(ds_path(legacy_layout ? legacy[i] : slots[i], path, false));
        memset(page, 0, sizeof(*page));
        DS_TRY(ds_file_write(path, page, sizeof(*page), false));
    }
    DS_TRY(ds_slot_provision(legacy_layout ? legacy : NULL, slots, missing));
    for (unsigned i = 0; i < 2; ++i) {
        DS_TRY(DS_CUT(i == PREPARE ? "allocate_j0" : "allocate_j1"));
        DS_TRY(read_slot(slots[i], i, &pair[i], page));
        if (pair[i].state != ZERO_SLOT) return ds_fault("journal_allocate");
    }
    return DATA_OK;
}

typedef struct {
    bool upgrade, mirror;
} slot_layout_t;

static data_status_t load_slots(slot_t *pair, page_t *page, slot_layout_t *layout)
{
    char dir[DS_PATH_CAP];
    DS_TRY(ds_path("state", dir, false));
    if (ds_type(dir) != DS_ABSENT) {
        if (ds_type(dir) != DS_DIRECTORY) return ds_fault("journal_directory");
        unsigned torn;
        DS_TRY(ds_slot_resume(&layout->mirror, &torn));
        for (unsigned i = 0; i < 2; ++i) {
            char path[DS_PATH_CAP];
            DS_TRY(ds_path(legacy[i], path, false));
            if (ds_type(path) != DS_ABSENT) layout->upgrade = true;
        }
        for (unsigned i = 0; i < 2; ++i) {
            if (layout->upgrade) {
                char path[DS_PATH_CAP];
                DS_TRY(ds_path(i ? "state/s1" : "state/s0", path, false));
                if (ds_type(path) != DS_ABSENT) return ds_fault("journal_ambiguous");
            } else if (torn & (1u << i)) {
                pair[i].state = ABSENT_SLOT;
                continue;
            }
            DS_TRY(read_slot(layout->upgrade ? legacy[i] : slots[i], i, &pair[i], page));
        }
    }
    // A survivor is evidence, not an unfinished factory allocation. Validate
    // its markers and file roles before creating or overwriting its peer.
    if (pair[PREPARE].state == VALID_SLOT || pair[COMMIT].state == VALID_SLOT ||
        pair[COMMIT].state == BASE_SLOT) return DATA_OK;
    if (incomplete(pair[0].state) || incomplete(pair[1].state)) {
        DS_TRY(allocate_slots(pair, page, layout->upgrade));
        *layout = (slot_layout_t){0};
    }
    return DATA_OK;
}

static data_status_t migrate_scripts(void);

static data_status_t provision_slots(const slot_t *pair, slot_layout_t layout)
{
    unsigned missing = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (pair[i].state == ABSENT_SLOT) missing |= 1u << i;
    }
    if (layout.upgrade || layout.mirror || missing)
        return ds_slot_provision(layout.upgrade ? legacy : NULL, slots, missing);
    return DATA_OK;
}

static data_status_t recover_slots(slot_t *pair)
{
    page_t *page = ds_alloc(sizeof(*page));
    if (!page) return DATA_BUSY;
    slot_layout_t layout = {0};
    data_status_t rc = load_slots(pair, page, &layout);
    ds_free(page, sizeof(*page));
    if (rc != DATA_OK) return rc;
    const slot_t *intent = &pair[PREPARE], *commit = &pair[COMMIT];
    have_baseline = commit->state == BASE_SLOT;
    uint32_t baseline_flags = commit->journal.edit.flags;
    if ((intent->state == ZERO_SLOT && commit->state == ZERO_SLOT) ||
        (have_baseline && intent->state != VALID_SLOT)) {
        // Only an uninitialized legacy journal or the explicitly marked
        // factory image is legal here. A migrated profile is not fresh DATA.
        DS_TRY(marker_bits(&known_flags));
        if (have_baseline && known_flags != baseline_flags) return ds_fault("marker_conflict");
        if (known_flags & (1u << DATA_QRP1_DONE)) return ds_fault("migration_missing_journal");
        static const char *const profiles[] = {
            "profile/people.json",
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            "profile/volume.json",
#endif
        };
        for (size_t i = 0; i < sizeof(profiles) / sizeof(*profiles); ++i) {
            paths_t paths;
            rc = paths_for(profiles[i], &paths, false);
            if (rc == DATA_NOT_FOUND) continue;
            if (rc != DATA_OK || ds_type(paths.live) != DS_ABSENT ||
                ds_type(paths.tomb) != DS_ABSENT || ds_type(paths.backup) != DS_ABSENT) {
                return ds_fault("profile_missing_journal");
            }
        }
        DS_TRY(provision_slots(pair, layout));
        return migrate_scripts();
    }
    const journal_t *chosen;
    bool committed = commit->state == VALID_SLOT;
    if (intent->state == VALID_SLOT) {
        chosen = &intent->journal;
        if (have_baseline && (chosen->edit.seq != 1 ||
            (chosen->edit.flags & baseline_flags) != baseline_flags)) return ds_fault("journal_order");
        if (committed) {
            const journal_t *prev = &commit->journal;
            if (chosen->edit.seq == prev->edit.seq) {
                if (memcmp(chosen, prev, sizeof(*chosen))) return ds_fault("journal_diverged");
            } else {
                if (chosen->edit.seq <= prev->edit.seq || chosen->edit.seq - prev->edit.seq != 1 ||
                    (chosen->edit.flags & prev->edit.flags) != prev->edit.flags) return ds_fault("journal_order");
                committed = false;
            }
        }
    } else if (committed) {
        chosen = &commit->journal;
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
            if (!strcmp(chosen->edit.rel, markers[i])) creating = 1u << i;
        }
    }
    if ((flags | creating) != chosen->edit.flags) return ds_fault("marker_conflict");
    // A profile conflict must leave even unrelated legacy files untouched.
    // Only a Lua journal can need moved siblings before it can be checked.
    const char *rel = chosen->edit.rel;
    bool lua = matches(rel, "", ".lua") || matches(rel, "Library/", ".lua");
    if (lua) DS_TRY(migrate_scripts());
    if (layout.upgrade || layout.mirror || intent->state != VALID_SLOT || commit->state != VALID_SLOT) {
        switch_t state;
        DS_TRY(check_switch(&chosen->edit, &state, committed));
        DS_TRY(provision_slots(pair, layout));
        // finish() writes a missing COMMIT after rolling forward. Mirror an
        // intact COMMIT only after checking the published file against it.
        if (intent->state != VALID_SLOT) DS_TRY(record(chosen, PREPARE));
    }
    DS_TRY(finish(chosen, committed));
    return lua ? DATA_OK : migrate_scripts();
}

// Move transaction siblings too, so a reset halfway through migration can
// resume before journal replay. Never overwrite an existing destination.
static data_status_t migrate_lua(const char *leaf, void *ctx)
{
    if (!matches(leaf, "", ".lua") && !matches(leaf, "", ".lua.del") &&
        !matches(leaf, "", ".lua.new") && !matches(leaf, "", ".lua.bak")) return DATA_OK;
    const char *dir = ctx;
    char rel[DS_NAME_CAP], from[DS_PATH_CAP], to[DS_PATH_CAP];
    strcpy(rel, dir);
    strcat(rel, "/");
    strcat(rel, leaf);
    DS_TRY(ds_path(rel, from, false));
    if (ds_type(from) != DS_REGULAR) return DATA_OK;
    strcpy(rel, !strcmp(dir, "lib") ? "Library/" : "");
    strcat(rel, leaf);
    DS_TRY(ds_path(rel, to, true));
    return ds_type(to) == DS_ABSENT ? ds_move(from, to) : DATA_OK;
}

static data_status_t migrate_scripts(void)
{
    DS_TRY(ds_visit("scripts", migrate_lua, "scripts"));
    return ds_visit("lib", migrate_lua, "lib");
}

// Examine only paths from a CRC-checked journal. Never mutate media or
// replace the original fault reason while collecting recovery evidence.
typedef struct {
    const char *kind;
    uint32_t size;
} evidence_t;

static evidence_t evidence(const char *path, const edit_t *edit)
{
    ds_sum_t sum;
    bool exists;
    if (ds_file_sum(path, &sum, &exists) != DATA_OK) return (evidence_t){"io", 0};
    if (!exists) return (evidence_t){"missing", 0};
    return (evidence_t){same_sum(sum, edit->next.sum) ? "next" :
                        same_sum(sum, edit->previous.sum) ? "prev" : "other", sum.size};
}

static void log_recovery(const slot_t *pair, data_status_t rc)
{
    const journal_t *j0 = pair[PREPARE].state == VALID_SLOT ? &pair[PREPARE].journal : NULL;
    const journal_t *j1 = pair[COMMIT].state == VALID_SLOT ? &pair[COMMIT].journal : NULL;
    const edit_t *edit = j0 ? &j0->edit : j1 ? &j1->edit : NULL;
    bool committed = j1 && (!j0 || !memcmp(j0, j1, sizeof(*j0)));
    evidence_t live = {"?", 0}, del = live, backed = live, staged = live;
    paths_t paths;
    if (edit && paths_for(edit->rel, &paths, false) == DATA_OK) {
        live = evidence(paths.live, edit);
        del = evidence(paths.tomb, edit);
        backed = evidence(paths.backup, edit);
        staged = evidence(paths.pending, edit);
    }
    int reset = 0;
#ifdef ESP_PLATFORM
    reset = esp_reset_reason();
#endif
    ESP_LOGE("data_store", "recover=%s reset=%d rel=%s committed=%d j0=%" PRIu64 " j1=%" PRIu64
             " current=%s:%" PRIu32 " del=%s:%" PRIu32 " backed=%s:%" PRIu32 " staged=%s:%" PRIu32,
             rc == DATA_READ_ONLY ? data_store_reason() : data_status_name(rc), reset,
             edit ? edit->rel : "-", committed, j0 ? j0->edit.seq : 0, j1 ? j1->edit.seq : 0,
             live.kind, live.size, del.kind, del.size, backed.kind, backed.size, staged.kind, staged.size);
}

data_status_t ds_recover(void)
{
    last_seq = 0;
    have_baseline = false;
    known_flags = 0;
    if (!current_index) current_index = ds_alloc(sizeof(*current_index));
    if (!current_index) return DATA_BUSY;
    memset(current_index, 0, sizeof(*current_index));
    slot_t *pair = ds_alloc(2 * sizeof(*pair));
    if (!pair) return DATA_BUSY;
    data_status_t rc = recover_slots(pair);
    if (rc == DATA_OK) {
        if (!current_index->rev) current_index->rev = 1;
        ds_catalog_compact(current_index);
    } else {
        log_recovery(pair, rc);
    }
    ds_free(pair, 2 * sizeof(*pair));
    return rc;
}
