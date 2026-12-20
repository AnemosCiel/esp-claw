// SPDX-License-Identifier: Apache-2.0
#include "catalog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { SCRIPT = 1, SKILL, LIBRARY };

_Static_assert(sizeof(ds_catalog_row_t) == 48, "fixed journal row size");
_Static_assert(DATA_FILE_MAX <= UINT16_MAX, "catalog length field too small");
_Static_assert(DATA_CATALOG_PATH >= sizeof("scripts/lib//init.lua") + DATA_SCRIPT_MAX,
               "public paths must fit an entry");

bool ds_catalog_path(const char *rel)
{
    return ds_public_path(rel) && strcmp(rel, "profile/people.json");
}

// Called only after the full relative path has passed the public grammar.
static unsigned key(const char *rel, char *stem)
{
    unsigned kind = !strncmp(rel, "skills/", 7) ? SKILL :
                    !strncmp(rel, "scripts/lib/", 12) ? LIBRARY : SCRIPT;
    const char *start = rel + (kind == LIBRARY ? 12 : kind == SKILL ? 7 : 8);
    size_t n = strcspn(start, "./");
    memcpy(stem, start, n);
    stem[n] = 0;
    return kind;
}

bool ds_catalog_pair(const char *first, const char *second)
{
    if (!ds_catalog_path(first) || !ds_catalog_path(second)) return false;
    char a[DATA_SCRIPT_MAX + 1], b[DATA_SCRIPT_MAX + 1];
    unsigned left = key(first, a), right = key(second, b);
    return ((left == SCRIPT && right == SKILL) || (left == SKILL && right == SCRIPT)) &&
           !strcmp(a, b);
}

static size_t lookup(const ds_catalog_index_t *index, const char *rel)
{
    char stem[DATA_SCRIPT_MAX + 1];
    unsigned kind = key(rel, stem);
    for (size_t i = 0; i < index->count; ++i) {
        if (index->rows[i].kind == kind && !strcmp(index->rows[i].stem, stem)) return i;
    }
    return index->count;
}

bool ds_catalog_valid(const ds_catalog_index_t *index)
{
    if ((index->format && index->format != 2) || index->count > DATA_CATALOG_MAX) return false;
    for (size_t i = 0; i < index->count; ++i) {
        const ds_catalog_row_t *row = &index->rows[i];
        if (row->kind < SCRIPT || row->kind > LIBRARY || row->rev < 2 ||
            row->rev > index->rev || !row->size || row->size > DATA_FILE_MAX ||
            !memchr(row->stem, 0, sizeof(row->stem)) ||
            !ds_stem_valid(row->stem, strlen(row->stem))) return false;
        for (size_t j = 0; j < i; ++j) {
            if (index->rows[j].kind == row->kind &&
                !strcasecmp(index->rows[j].stem, row->stem)) return false;
        }
    }
    return true;
}

data_status_t ds_catalog_change(ds_catalog_index_t *index, const char *rel,
                                ds_sum_t sum, bool deleting, uint64_t revision)
{
    if (revision < 2) return DATA_LIMIT;
    size_t pos = lookup(index, rel);
    index->rev = revision;
    if (deleting) {
        if (pos < index->count) {
            index->rows[pos] = index->rows[--index->count];
            memset(&index->rows[index->count], 0, sizeof(index->rows[0]));
        }
    } else {
        if (pos == DATA_CATALOG_MAX) return DATA_LIMIT;
        ds_catalog_row_t *row = &index->rows[pos];
        row->kind = key(rel, row->stem);
        row->size = (uint16_t)sum.size;
        row->crc = sum.crc;
        row->rev = revision;
        if (pos == index->count) ++index->count;
    }
    return DATA_OK;
}

// FAT lookups are case-insensitive. Compare directory spellings before
// following a component or opening its reserved transaction siblings.
typedef struct {
    const char *part;
    bool leaf;
    bool found;
} probe_t;

static data_status_t match_part(const char *name, void *ctx)
{
    probe_t *p = ctx;
    size_t n = strlen(p->part);
    if (strncasecmp(name, p->part, n)) return DATA_OK;
    if (name[n] && (!p->leaf || (strcasecmp(name + n, ".del") &&
        strcasecmp(name + n, ".new") && strcasecmp(name + n, ".bak")))) return DATA_OK;
    if (strncmp(name, p->part, n) || strpbrk(name + n, "ABCDEFGHIJKLMNOPQRSTUVWXYZ")) {
        return DATA_CONFLICT;
    }
    if (!name[n]) p->found = true;
    return DATA_OK;
}

data_status_t ds_catalog_check(const char *rel, bool writing)
{
    if (writing && strpbrk(rel, "ABCDEFGHIJKLMNOPQRSTUVWXYZ")) return DATA_INVALID;
    char dir[DATA_CATALOG_PATH] = {0}, parts[DATA_CATALOG_PATH];
    strcpy(parts, rel);
    char *part = parts;
    for (;;) {
        char *slash = strchr(part, '/');
        if (slash) *slash = 0;
        probe_t probe = {.part = part, .leaf = !slash};
        DS_TRY(ds_visit(dir, match_part, &probe));
        if (*dir) strcat(dir, "/");
        strcat(dir, part);
        char path[DS_PATH_CAP];
        DS_TRY(ds_path(dir, path, false));
        ds_type_t type = ds_type(path);
        if (type == DS_BAD) return DATA_IO;
        if (!probe.found && type != DS_ABSENT) return DATA_CONFLICT;
        if (!slash || type == DS_ABSENT) return DATA_OK;
        if (type != DS_DIRECTORY) return DATA_IO;
        part = slash + 1;
    }
}

static data_status_t metadata(data_catalog_entry_t *entry)
{
    char path[DS_PATH_CAP];
    const ds_catalog_index_t *index = ds_catalog_current();
    size_t pos = lookup(index, entry->rel);
    data_status_t rc = ds_path(entry->rel, path, false);
    if (rc == DATA_NOT_FOUND && pos != index->count) return DATA_IO;
    if (rc != DATA_OK) return rc;
    ds_sum_t sum;
    bool exists;
    DS_TRY(ds_file_sum(path, &sum, &exists));
    char *suffix = path + strlen(path);
    strcpy(suffix, ".bak");
    if (ds_type(path) != DS_ABSENT) return DATA_IO;
    strcpy(suffix, ".del");
    if (!exists) {
        if (pos != index->count) return DATA_IO;
        if (ds_type(path) != DS_ABSENT) {
            char token[sizeof(DS_TOMBSTONE)];
            size_t n;
            if (ds_file_read(path, token, sizeof(token), &n) != DATA_OK ||
                n != sizeof(DS_TOMBSTONE) - 1 || memcmp(token, DS_TOMBSTONE, n)) return DATA_IO;
        }
        return DATA_NOT_FOUND;
    }
    if (ds_type(path) != DS_ABSENT) return DATA_IO;
    entry->rev = 1;
    if (pos < index->count) {
        const ds_catalog_row_t *row = &index->rows[pos];
        if (row->size != sum.size || row->crc != sum.crc) return DATA_IO;
        entry->rev = row->rev;
    }
    entry->size = sum.size;
    entry->crc32 = sum.crc;
    return DATA_OK;
}

typedef struct {
    data_catalog_entry_t *entries;
    size_t cap, count;
    unsigned kind;
} scan_t;

static data_status_t collect(const char *name, void *ctx)
{
    scan_t *scan = ctx;
    data_catalog_entry_t file = {0};
    const char *format = scan->kind == LIBRARY ? "scripts/lib/%s/init.lua" :
                         scan->kind == SKILL ? "skills/%s" : "scripts/%s";
    int n = snprintf(file.rel, sizeof(file.rel), format, name);
    if (n <= 0 || (size_t)n >= sizeof(file.rel) || !ds_catalog_path(file.rel)) return DATA_OK;
    if (scan->kind == LIBRARY && ds_catalog_check(file.rel, false) != DATA_OK) return DATA_OK;
    // A bad legacy file does not invalidate unrelated programs. A direct
    // read still reports its error and a create cannot overwrite it.
    if (metadata(&file) != DATA_OK) return DATA_OK;
    if (scan->count >= scan->cap) return DATA_LIMIT;
    if (scan->entries) scan->entries[scan->count] = file;
    ++scan->count;
    return DATA_OK;
}

static data_status_t scan_directory(scan_t *scan, const char *rel, unsigned kind)
{
    char path[DS_PATH_CAP];
    DS_TRY(ds_path(rel, path, false));
    ds_type_t type = ds_type(path);
    if (type == DS_BAD) return DATA_IO;
    if (type != DS_DIRECTORY) return DATA_OK;
    scan->kind = kind;
    DS_TRY(ds_visit(rel, collect, scan));
    if (kind == SCRIPT) return scan_directory(scan, "scripts/lib", LIBRARY);
    return DATA_OK;
}

static data_status_t enumerate(scan_t *scan)
{
    DS_TRY(scan_directory(scan, "scripts", SCRIPT));
    return scan_directory(scan, "skills", SKILL);
}

static int compare_entries(const void *a, const void *b)
{
    return strcmp(((const data_catalog_entry_t *)a)->rel, ((const data_catalog_entry_t *)b)->rel);
}

static data_status_t read_entry(ds_catalog_query_t *q, void *bytes, size_t cap)
{
    data_catalog_entry_t *entry = &q->files[0];
    DS_TRY(ds_catalog_check(entry->rel, false));
    DS_TRY(metadata(entry));
    if (q->rev && q->rev != entry->rev) return DATA_CONFLICT;
    if (!cap) return DATA_OK;
    if (entry->size > cap) return DATA_LIMIT;
    char path[DS_PATH_CAP];
    size_t len;
    DS_TRY(ds_path(entry->rel, path, false));
    DS_TRY(ds_file_read(path, bytes, cap, &len));
    return len == entry->size && ds_crc32(bytes, len) == entry->crc32 ? DATA_OK : DATA_IO;
}

data_status_t ds_catalog_run(ds_catalog_query_t *q, void *bytes, size_t cap)
{
    const ds_catalog_index_t *index = ds_catalog_current();
    if (q->op == CAT_LIST) {
        scan_t scan = {.entries = bytes, .cap = cap / sizeof(data_catalog_entry_t)};
        DS_TRY(enumerate(&scan));
        if (scan.count > 1) qsort(bytes, scan.count, sizeof(data_catalog_entry_t), compare_entries);
        q->count = scan.count;
        q->rev = index->rev;
        return DATA_OK;
    }
    if (q->op == CAT_READ) return read_entry(q, bytes, cap);

    int added = 0;
    for (size_t i = 0; i < q->count; ++i) {
        const data_catalog_edit_t *edit = &q->edits[i];
        data_status_t rc = ds_catalog_check(edit->rel, true);
        if (q->op == CAT_SEED && rc == DATA_CONFLICT) return DATA_EXISTS;
        if (rc != DATA_OK) return rc;
        if (q->op == CAT_SEED) {
            // Never replace an existing file, even if an older installation
            // changed its bytes without updating the current revision table.
            char path[DS_PATH_CAP];
            rc = ds_path(edit->rel, path, false);
            if (rc == DATA_OK) {
                if (ds_type(path) == DS_REGULAR) return DATA_EXISTS;
                strcat(path, ".del");
                if (ds_type(path) == DS_REGULAR) return DATA_EXISTS;
            } else if (rc != DATA_NOT_FOUND) return rc;
        }
        rc = metadata(&q->files[i]);
        if (rc != DATA_OK && rc != DATA_NOT_FOUND) return rc;
        if (q->op == CAT_SEED && rc == DATA_OK) return DATA_EXISTS;
        if (edit->deleting && rc == DATA_NOT_FOUND) return DATA_NOT_FOUND;
        if (edit->expected_rev != q->files[i].rev) return DATA_CONFLICT;
        if (rc == DATA_NOT_FOUND) ++added;
        if (edit->deleting) --added;
    }
    if (added > 0) {
        scan_t scan = {.cap = DATA_CATALOG_MAX - (size_t)added};
        DS_TRY(enumerate(&scan));
    }
    if (index->rev == UINT64_MAX) return DATA_LIMIT;
    q->rev = index->rev + 1;
    return ds_catalog_publish(q);
}
