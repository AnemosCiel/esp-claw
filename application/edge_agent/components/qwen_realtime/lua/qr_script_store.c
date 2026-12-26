// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32) && !defined(ESP_PLATFORM) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "qr_script_store.h"
#include "qr_lua_defaults.h"

#include "data_catalog.h"
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

// The dedicated app links claw_paths.c directly. Its include path is private to main.
#include "../../../../../components/claw_modules/claw_core/include/claw_paths.h"
#include "data_store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#endif

#ifdef ESP_PLATFORM
enum { PATH_CAP = 128 }; // claw_paths root <= 31, scripts, lib, stem, init.lua, staging suffix.
#else
enum { PATH_CAP = 512 };
#endif
typedef enum { ABSENT, DIRECTORY, REGULAR, OTHER } kind_t;

static kind_t kind(const char *path)
{
#ifdef _WIN32
    DWORD flags = GetFileAttributesA(path);
    if (flags == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? ABSENT : OTHER;
    }
    if (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) return OTHER;
    return flags & FILE_ATTRIBUTE_DIRECTORY ? DIRECTORY : REGULAR;
#else
    struct stat st;
#ifdef ESP_PLATFORM
    // The S31 FAT backend has no symbolic links or lstat.
    int rc = stat(path, &st);
#else
    int rc = lstat(path, &st);
#endif
    if (rc != 0) return errno == ENOENT ? ABSENT : OTHER;
    return S_ISDIR(st.st_mode) ? DIRECTORY : S_ISREG(st.st_mode) ? REGULAR : OTHER;
#endif
}

static bool directory(const char *path, bool create)
{
    kind_t k = kind(path);
    (void)create;
    return k == DIRECTORY;
}

static const char *check_workspace(const char *root, bool *done)
{
    if (!data_store_ready()) return "storage_unavailable";
    char expected[PATH_CAP];
    if (!root || claw_paths_join(CLAW_PATH_DATA, "scripts", expected, sizeof(expected)) != ESP_OK ||
        strcmp(root, expected) || strlen(root) + QR_SCRIPT_NAME_MAX + 24 >= PATH_CAP)
        return "invalid_root";
    data_status_t status = data_marked(DATA_SEED_DONE, done);
    return status == DATA_OK ? NULL : data_status_name(status);
}

static bool valid_stem(const char *s)
{
    if (!s || !*s) return false;
    for (size_t i = 0; s[i]; ++i) {
        if (i >= QR_SCRIPT_NAME_MAX) return false;
        if (s[i] != '_' && !(s[i] >= 'a' && s[i] <= 'z') && !(s[i] >= 'A' && s[i] <= 'Z') &&
            !(s[i] >= '0' && s[i] <= '9')) return false;
    }
    // Keep the same namespace on FAT and Windows hosts.
    return strcasecmp(s, "con") && strcasecmp(s, "nul") && strcasecmp(s, "prn") && strcasecmp(s, "aux") &&
           !(strlen(s) == 4 && (!strncasecmp(s, "com", 3) || !strncasecmp(s, "lpt", 3)) &&
             s[3] >= '0' && s[3] <= '9');
}

const char *qr_script_check_name(const char *stem)
{
    if (!valid_stem(stem)) return "invalid_name";
    return !strncasecmp(stem, "espclaw_", 8) ? "reserved" : NULL;
}

// Caller has validated root, stem and combined capacity.
static bool resolve(char *path, const char *root, bool library, const char *stem, bool create)
{
    strcpy(path, root);
    if (library) {
        strcat(path, "/lib");
        if (!directory(path, create)) return false;
        strcat(path, "/");
        strcat(path, stem);
        if (!directory(path, create)) return false;
        strcat(path, "/init.lua");
    } else {
        strcat(path, "/");
        strcat(path, stem);
        strcat(path, ".lua");
    }
    return true;
}

// UTF-8 text only. Reject binary chunks, C0 controls except whitespace and blank sources.
static bool valid_source(const char *source, size_t n)
{
    if (!source || !n || n > QR_SCRIPT_MAX) return false;
    const unsigned char *s = (const unsigned char *)source;
    bool content = false;
    for (size_t i = 0; i < n;) {
        unsigned c = s[i++];
        if (c == '\t' || c == '\r' || c == '\n' || c == ' ') continue;
        if (c < 32 || c == 127) return false;
        if (c >= 128) {
            if (c < 0xc2 || c > 0xf4) return false;
            unsigned tail = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            if (n - i < tail) return false;
            c &= 0x3f >> tail;
            for (unsigned j = 0; j < tail; ++j) {
                if ((s[i] & 0xc0) != 0x80) return false;
                c = (c << 6) | (s[i++] & 0x3f);
            }
            if ((tail == 2 && c < 0x800) || (tail == 3 && c < 0x10000) ||
                (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff || c == 0xfeff) return false;
        }
        content = true;
    }
    return content;
}


static bool parse_name(const char *entry, bool library, char *stem)
{
    size_t n = strlen(entry);
    if (!library) {
        if (n <= 4 || strcasecmp(entry + n - 4, ".lua")) return false;
        n -= 4;
    }
    if (n > QR_SCRIPT_NAME_MAX) return false;
    memcpy(stem, entry, n);
    stem[n] = 0;
    return valid_stem(stem);
}

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
_Static_assert(ARRAY_LEN(qr_builtins) == SKILL_BUILTIN_MAX, "incomplete factory skills");

void qr_skills_registry_init(void)
{
    const char *error = skill_registry_init(qr_builtins, ARRAY_LEN(qr_builtins));
#ifdef ESP_PLATFORM
    if (error) ESP_LOGW("qr_script_store", "Skill registry unavailable: %s", error);
#else
    (void)error;
#endif
}

typedef enum { SEED_CLI, SEED_SKILL, SEED_TRUSTED } seed_kind_t;

// Only a confirmed content difference permits replacement. Never treat a
// revision conflict, an ambiguous path or a failed read as stale content.
static data_status_t seed_matches(const data_catalog_edit_t *edit, const data_catalog_entry_t *info,
                                  bool *same)
{
    *same = false;
    if (strcmp(info->rel, edit->rel)) return DATA_EXISTS;
    if (info->size != edit->size) return DATA_OK;
    void *buf = malloc(edit->size);
    if (!buf) return DATA_FULL;
    data_catalog_entry_t current;
    data_status_t s = data_catalog_read(edit->rel, info->rev, buf, edit->size, &current);
    if (s == DATA_CONFLICT || s == DATA_NOT_FOUND) s = DATA_EXISTS;
    if (s == DATA_OK) {
        if (current.rev != info->rev || current.size != info->size || strcmp(current.rel, edit->rel))
            s = DATA_EXISTS;
        else
            *same = !memcmp(buf, edit->data, edit->size);
    }
    free(buf);
    return s;
}

// Boot is serialized before any control writer starts. Missing files still
// use the owner's tombstone-aware seed operation.
static data_status_t seed_pair(const qr_default_file_t files[2], seed_kind_t type)
{
    data_catalog_entry_t info[2];
    data_catalog_edit_t edits[2] = {0};
    bool live[2];
    for (size_t i = 0; i < 2; ++i) {
        edits[i].rel = files[i].path;
        edits[i].data = files[i].source;
        edits[i].size = strlen(files[i].source);
        data_status_t s = data_catalog_read(files[i].path, 0, NULL, 0, &info[i]);
        // A historical FAT alias makes only this package ambiguous.
        if (s == DATA_CONFLICT) return DATA_EXISTS;
        if (s != DATA_OK && s != DATA_NOT_FOUND) return s;
        live[i] = s == DATA_OK;
    }
    if (live[0] && live[1]) {
        if (type != SEED_TRUSTED) return DATA_EXISTS;
        // Registry privileges require both files to match this APP byte for byte.
        bool changed = false;
        for (size_t i = 0; i < 2; ++i) {
            edits[i].expected_rev = info[i].rev;
            bool same;
            data_status_t s = seed_matches(&edits[i], &info[i], &same);
            if (s != DATA_OK) return s;
            if (!same) changed = true;
        }
        return changed ? data_catalog_apply(edits, 2, NULL, NULL, NULL) : DATA_EXISTS;
    }
    if (!live[0] && !live[1]) {
        if (type != SEED_CLI) return data_catalog_seed(edits, 2, NULL);
        // CLI libraries and scripts are separate transactions. Publish the
        // dependency first so a deleted library cannot enable a new caller.
        data_status_t s = data_catalog_seed(edits, 1, NULL);
        return s == DATA_OK ? data_catalog_seed(edits + 1, 1, NULL) : s;
    }
    size_t i = live[0] ? 0 : 1;
    bool same;
    data_status_t s = seed_matches(&edits[i], &info[i], &same);
    if (s != DATA_OK) return s;
    return same ? data_catalog_seed(&edits[1 - i], 1, NULL) : DATA_EXISTS;
}

static data_status_t seed_catalog(bool upgrade)
{
    for (size_t i = 0; i < ARRAY_LEN(qr_builtins); ++i) {
        const skill_builtin_t *b = &qr_builtins[i];
        bool trusted = !strcmp(b->name, "local_weather") || !strcmp(b->name, "wake_guard") ||
                       !strcmp(b->name, "timer_alarm") || !strcmp(b->name, "light_scene");
        if (upgrade && !trusted) continue;
        char script[DATA_CATALOG_PATH], manifest[DATA_CATALOG_PATH];
        int n = snprintf(script, sizeof(script), "scripts/%s.lua", b->name);
        int m = snprintf(manifest, sizeof(manifest), "skills/%s.json", b->name);
        if (n < 0 || (size_t)n >= sizeof(script) || m < 0 || (size_t)m >= sizeof(manifest))
            return DATA_INVALID;
        const qr_default_file_t pair[] = {{script, b->source}, {manifest, b->manifest}};
        data_status_t s = seed_pair(pair, trusted ? SEED_TRUSTED : SEED_SKILL);
        if (s != DATA_OK && s != DATA_EXISTS) return s;
    }
    if (upgrade) return DATA_OK;
    for (size_t i = 0; i < ARRAY_LEN(qr_cli_defaults); ++i) {
        data_status_t s = seed_pair(qr_cli_defaults[i], SEED_CLI);
        if (s != DATA_OK && s != DATA_EXISTS) return s;
    }
    return DATA_OK;
}

const char *qr_script_seed(const char *root)
{
    bool done = false;
    const char *error = check_workspace(root, &done);
    if (!error && done) {
        // APP-only upgrades retain DATA. Refresh only the trusted pairs;
        // a full volume must not disable otherwise working CLI scripts.
        data_status_t upgrade = seed_catalog(true);
#ifdef ESP_PLATFORM
        if (upgrade != DATA_OK) ESP_LOGW("qr_script_store", "Wave 4 seed: %s", data_status_name(upgrade));
#else
        (void)upgrade;
#endif
        return NULL;
    }
    if (error || done) return error;
    data_status_t seeded = seed_catalog(false);
    if (seeded != DATA_OK) return data_status_name(seeded);
    data_status_t status = data_mark(DATA_SEED_DONE);
    return status == DATA_OK ? NULL : data_status_name(status);
}

const char *qr_script_save(const char *root, bool library, const char *stem,
                           const char *source, size_t length)
{
    const char *error = qr_script_check_name(stem);
    if (error) return error;
    if (!valid_source(source, length)) return "invalid_source";
    bool done = false;
    error = check_workspace(root, &done);
    if (error || !done) return error ? error : "storage_unavailable";
    char rel[sizeof("scripts/lib//init.lua") + QR_SCRIPT_NAME_MAX];
    int n = snprintf(rel, sizeof(rel), library ? "scripts/lib/%s/init.lua" : "scripts/%s.lua", stem);
    if (n < 0 || (size_t)n >= sizeof(rel)) return "invalid_path";
    data_status_t status = data_write(rel, source, length, 1, true);
    return status == DATA_OK ? NULL : data_status_name(status);
}

const char *qr_script_list(const char *root, qr_script_visit_t visit, void *ctx)
{
    if (!visit) return "invalid_args";
    bool done = false;
    const char *error = check_workspace(root, &done);
    if (error || !done) return error ? error : "storage_unavailable";
    for (int library = 0; library <= 1; ++library) {
        char path[PATH_CAP], stem[QR_SCRIPT_NAME_MAX + 1];
        strcpy(path, root);
        if (library) strcat(path, "/lib");
        if (library && kind(path) == ABSENT) continue;
        if (!directory(path, false)) return "invalid_path";
        DIR *dir = opendir(path);
        if (!dir) return "read_failed";
        const char *err = NULL;
        for (;;) {
            errno = 0;
            struct dirent *entry = readdir(dir);
            if (!entry) {
#ifdef _WIN32
                // MinGW _findnext uses ENOENT at the end of the search.
                if (errno && errno != ENOENT) err = "read_failed";
#else
                if (errno) err = "read_failed";
#endif
                break;
            }
            if (!parse_name(entry->d_name, library, stem) ||
                !resolve(path, root, library, stem, false) || kind(path) != REGULAR) continue;
            if (!visit(library, stem, ctx)) {
                err = "cancelled";
                break;
            }
        }
        if (closedir(dir) && !err) err = "read_failed";
        if (err) return err;
    }
    return NULL;
}
