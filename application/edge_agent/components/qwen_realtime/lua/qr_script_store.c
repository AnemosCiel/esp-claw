// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32) && !defined(ESP_PLATFORM) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "qr_script_store.h"
#include "qr_lua_defaults.h"

#if defined(S31_WAVE3) && S31_WAVE3 == 1
#include "data_catalog.h"
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif
#define CATALOG_SEED 1
#else
#define CATALOG_SEED 0
#endif

#if defined(ESP_PLATFORM) || defined(QR_SCRIPT_DATA_STORE) || CATALOG_SEED
#define STORE_OWNER 1
// The dedicated app links claw_paths.c directly. Its include path is private to main.
#include "../../../../../components/claw_modules/claw_core/include/claw_paths.h"
#include "data_store.h"
#else
// Standalone host fixtures have no mounted volume or owner task.
#define STORE_OWNER 0
#endif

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
#if STORE_OWNER
    (void)create;
    return k == DIRECTORY;
#else
    if (!create || k != ABSENT) return k == DIRECTORY;
#ifdef _WIN32
    return _mkdir(path) == 0;
#else
    return mkdir(path, 0700) == 0;
#endif
#endif
}

#if STORE_OWNER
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
#else
static bool root_ok(const char *root, bool create)
{
    if (!root || !*root || strlen(root) + QR_SCRIPT_NAME_MAX + 24 >= PATH_CAP) return false;
    size_t n = strlen(root);
    if (n < 8 || strcmp(root + n - 7, "scripts") ||
        (root[n - 8] != '/' && root[n - 8] != '\\')) return false;
#ifdef _WIN32
    if (root[1] != ':' || (root[2] != '\\' && root[2] != '/')) return false;
    size_t start = 3;
#else
    if (root[0] != '/') return false;
    size_t start = 1;
#endif
    // Check ancestors as well as the leaf on hosts supporting links.
    char path[PATH_CAP];
    strcpy(path, root);
    for (size_t i = start;; ++i) {
        if (path[i] && path[i] != '/' && path[i] != '\\') continue;
        char sep = path[i];
        path[i] = 0;
        if (start == i || !strcmp(path + start, ".") || !strcmp(path + start, "..")) return false;
        if (!sep) return directory(path, create);
        if (!directory(path, false)) return false;
        path[i] = sep;
        start = i + 1;
    }
}
#endif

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

#if !STORE_OWNER
static const char *publish(const char *path, const char *source, size_t length)
{
    char tmp[PATH_CAP];
    int fd = -1;
    // Never reuse or remove an existing staging file left by an interrupted write.
    for (unsigned i = 0; i < 16; ++i) {
        int n = snprintf(tmp, sizeof(tmp), "%s.tmp%u", path, i);
        if (n < 0 || (size_t)n >= sizeof(tmp)) return "invalid_path";
#ifdef _WIN32
        fd = _open(tmp, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
#endif
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) return "write_failed";
#ifdef _WIN32
    bool ok = _write(fd, source, (unsigned)length) == (int)length && _commit(fd) == 0;
    if (_close(fd)) ok = false;
#else
    bool ok = write(fd, source, length) == (ssize_t)length && fsync(fd) == 0;
    if (close(fd)) ok = false;
#endif
#ifdef _WIN32
    if (ok && MoveFileA(tmp, path)) return NULL;
#else
    // POSIX rename replaces the destination. Publish with a non-replacing link.
    if (ok && link(tmp, path) == 0) {
        unlink(tmp);
        return NULL;
    }
#endif
    remove(tmp);
    return "write_failed";
}
#endif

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

#if CATALOG_SEED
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

// Boot is serialized before any control writer starts. Never attach a missing
// partner by name, revision or CRC alone. A tombstone looks absent to readers,
// so even a verified repair must use the owner's tombstone-aware seed operation.
static data_status_t seed_pair(const qr_default_file_t files[2], bool skill)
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
    if (live[0] && live[1]) return DATA_EXISTS;
    if (!live[0] && !live[1]) {
        if (skill) return data_catalog_seed(edits, 2, NULL);
        // CLI libraries and scripts are separate transactions. Publish the
        // dependency first so a deleted library cannot enable a new caller.
        data_status_t s = data_catalog_seed(edits, 1, NULL);
        return s == DATA_OK ? data_catalog_seed(edits + 1, 1, NULL) : s;
    }
    size_t i = live[0] ? 0 : 1;
    if (strcmp(info[i].rel, edits[i].rel) || info[i].size != edits[i].size) return DATA_EXISTS;
    void *buf = malloc(edits[i].size);
    if (!buf) return DATA_FULL;
    uint64_t rev = info[i].rev;
    data_status_t s = data_catalog_read(edits[i].rel, rev, buf, edits[i].size, &info[i]);
    // A changed or removed partner invalidates the repair, even if the new
    // bytes match. Do not retry against the latest version or mask I/O errors.
    if (s == DATA_CONFLICT || s == DATA_NOT_FOUND) s = DATA_EXISTS;
    if (s == DATA_OK && (info[i].rev != rev || info[i].size != edits[i].size ||
                         strcmp(info[i].rel, edits[i].rel) ||
                         memcmp(buf, edits[i].data, edits[i].size))) s = DATA_EXISTS;
    free(buf);
    return s == DATA_OK ? data_catalog_seed(&edits[1 - i], 1, NULL) : s;
}

static data_status_t seed_catalog(bool upgrade)
{
    for (size_t i = 0; i < ARRAY_LEN(qr_builtins); ++i) {
        const skill_builtin_t *b = &qr_builtins[i];
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (upgrade && strcmp(b->name, "local_weather") && strcmp(b->name, "wake_guard")) continue;
#endif
        char script[DATA_CATALOG_PATH], manifest[DATA_CATALOG_PATH];
        int n = snprintf(script, sizeof(script), "scripts/%s.lua", b->name);
        int m = snprintf(manifest, sizeof(manifest), "skills/%s.json", b->name);
        if (n < 0 || (size_t)n >= sizeof(script) || m < 0 || (size_t)m >= sizeof(manifest))
            return DATA_INVALID;
        const qr_default_file_t pair[] = {{script, b->source}, {manifest, b->manifest}};
        data_status_t s = seed_pair(pair, true);
        if (s != DATA_OK && s != DATA_EXISTS) return s;
    }
    if (upgrade) return DATA_OK;
    for (size_t i = 0; i < ARRAY_LEN(qr_cli_defaults); ++i) {
        data_status_t s = seed_pair(qr_cli_defaults[i], false);
        if (s != DATA_OK && s != DATA_EXISTS) return s;
    }
    return DATA_OK;
}
#endif

const char *qr_script_seed(const char *root)
{
#if STORE_OWNER
    bool done = false;
    const char *error = check_workspace(root, &done);
#if CATALOG_SEED && defined(S31_WAVE4) && S31_WAVE4 == 1
    if (!error && done) {
        // Existing boards already have seed.ok. Add only the Wave 4 pairs,
        // respecting tombstones and user edits. A full volume must not
        // disable working CLI scripts just because a new pair did not fit.
        data_status_t upgrade = seed_catalog(true);
#ifdef ESP_PLATFORM
        if (upgrade != DATA_OK) ESP_LOGW("qr_script_store", "Wave 4 seed: %s", data_status_name(upgrade));
#else
        (void)upgrade;
#endif
        return NULL;
    }
#endif
    if (error || done) return error;
#if CATALOG_SEED
    data_status_t seeded = seed_catalog(false);
    if (seeded != DATA_OK) return data_status_name(seeded);
#else
    // A reset before the final marker retries create-only transactions. Keep
    // pre-existing edits, including files supplied by the factory image.
    for (size_t i = 0; i < sizeof(qr_lua_defaults) / sizeof(qr_lua_defaults[0]); ++i) {
        const qr_default_file_t *f = &qr_lua_defaults[i];
        data_status_t status = data_write(f->path, f->source, strlen(f->source), 1, true);
        // The owner distinguishes a regular file or tombstone (EXISTS) from
        // a directory conflict (I/O error). Never bypass it to probe a path.
        if (status != DATA_OK && status != DATA_EXISTS) return data_status_name(status);
    }
#endif
    data_status_t status = data_mark(DATA_SEED_DONE);
    return status == DATA_OK ? NULL : data_status_name(status);
#else
    if (!root_ok(root, true)) return "invalid_root";
    for (size_t i = 0; i < sizeof(qr_lua_defaults) / sizeof(qr_lua_defaults[0]); ++i) {
        const qr_default_file_t *f = &qr_lua_defaults[i];
        bool library = !strncmp(f->path, "lib/", 4);
        char stem[QR_SCRIPT_NAME_MAX + 1], path[PATH_CAP];
        if (library) {
            const char *start = f->path + 4, *slash = strchr(start, '/');
            if (!slash || strcmp(slash, "/init.lua") || slash - start > QR_SCRIPT_NAME_MAX) return "invalid_default";
            memcpy(stem, start, (size_t)(slash - start));
            stem[slash - start] = 0;
            if (!valid_stem(stem)) return "invalid_default";
        } else if (!parse_name(f->path, false, stem)) return "invalid_default";
        if (!resolve(path, root, library, stem, true)) return "invalid_path";
        kind_t k = kind(path);
        if (k == REGULAR) continue;
        if (k != ABSENT) return "invalid_path";
        size_t n = strlen(f->source);
        if (!valid_source(f->source, n)) return "invalid_default";
        const char *err = publish(path, f->source, n);
        if (err) return err;
    }
    return NULL;
#endif
}

const char *qr_script_save(const char *root, bool library, const char *stem,
                           const char *source, size_t length)
{
    const char *error = qr_script_check_name(stem);
    if (error) return error;
    if (!valid_source(source, length)) return "invalid_source";
#if STORE_OWNER
    bool done = false;
    error = check_workspace(root, &done);
    if (error || !done) return error ? error : "storage_unavailable";
    char rel[sizeof("scripts/lib//init.lua") + QR_SCRIPT_NAME_MAX];
    int n = snprintf(rel, sizeof(rel), library ? "scripts/lib/%s/init.lua" : "scripts/%s.lua", stem);
    if (n < 0 || (size_t)n >= sizeof(rel)) return "invalid_path";
    data_status_t status = data_write(rel, source, length, 1, true);
    return status == DATA_OK ? NULL : data_status_name(status);
#else
    if (!root_ok(root, false)) return "invalid_root";
    char path[PATH_CAP];
    if (!resolve(path, root, library, stem, true)) return "invalid_path";
    if (kind(path) != ABSENT) return "exists";
    return publish(path, source, length);
#endif
}

const char *qr_script_list(const char *root, qr_script_visit_t visit, void *ctx)
{
    if (!visit) return "invalid_args";
#if STORE_OWNER
    bool done = false;
    const char *error = check_workspace(root, &done);
    if (error || !done) return error ? error : "storage_unavailable";
#else
    if (!root_ok(root, false)) return "invalid_root";
#endif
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
