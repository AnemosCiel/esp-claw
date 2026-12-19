// SPDX-License-Identifier: Apache-2.0
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "qr_script_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static bool visit(bool library, const char *stem, void *ctx)
{
    if (!ctx) return false;
    CHECK(!strncmp(stem, "espclaw_", 8) || !strcmp(stem, library ? "1_Custom" : "custom"));
    ((unsigned *)ctx)[library]++;
    return true;
}

static const char *contents(const char *path)
{
    static char data[QR_SCRIPT_MAX + 1];
    FILE *fp = fopen(path, "rb");
    CHECK(fp);
    size_t n = fread(data, 1, sizeof(data), fp);
    CHECK(n > 0 && n <= QR_SCRIPT_MAX && feof(fp) && !ferror(fp));
    CHECK(!fclose(fp));
    data[n] = 0;
    return data;
}

int main(void)
{
    // CI owns a fresh TemporaryDirectory under .ci/host and cleans it on failure too.
    char root[512];
    CHECK(getcwd(root, sizeof(root) - 10) != NULL);
    const char *base = strrchr(root, '/');
#ifdef _WIN32
    const char *backslash = strrchr(root, '\\');
    if (backslash && (!base || backslash > base)) base = backslash;
#endif
    CHECK(base && !strncmp(base + 1, "script-store-", 13));
    CHECK(access("scripts", F_OK) != 0);
    CHECK(qr_script_seed(root));
    CHECK(qr_script_save(root, false, "test", "x", 1));
    strcat(root, "/scripts");
    CHECK(qr_script_seed("relative"));
    CHECK(qr_script_save(root, false, "test", "x", 1));
    CHECK(access("scripts", F_OK) != 0);
    CHECK(!qr_script_seed(root));
    unsigned counts[2] = {0};
    CHECK(!qr_script_list(root, visit, counts));
    CHECK(counts[0] == 3 && counts[1] == 3);
    CHECK(qr_script_list(root, visit, NULL));

    CHECK(strstr(contents("scripts/espclaw_duration.lua"), "lib.espclaw_duration"));
    contents("scripts/lib/espclaw_units/init.lua");
    CHECK(qr_script_save(root, false, "espclaw_duration", "x", 1));
    CHECK(qr_script_save(root, true, "espclaw_other", "x", 1));
    CHECK(qr_script_save(root, false, "EsPclaw_Other", "x", 1));
    CHECK(qr_script_save(root, false, "Com1", "x", 1));
    CHECK(qr_script_save(root, false, "NUL", "x", 1));
    CHECK(!qr_script_check_name("1_ABC"));
    CHECK(!qr_script_check_name("_1234567890123456789012345678901"));
    CHECK(qr_script_check_name("_12345678901234567890123456789012"));
    CHECK(qr_script_save(root, true, "../out", "x", 1));
    CHECK(qr_script_save(root, false, "x\\out", "x", 1));
    CHECK(qr_script_save(root, false, "x", "\x1bLua", 4));
    CHECK(qr_script_save(root, false, "x", "a\0b", 3));
    CHECK(qr_script_save(root, false, "x", "\n\t ", 3));
    CHECK(qr_script_save(root, false, "x", "\xf0\x80", 2));
    CHECK(qr_script_save(root, false, "x", "x", QR_SCRIPT_MAX + 1));

    // A preserved edit and an interrupted upload must both survive reseeding.
    FILE *fp = fopen("scripts/espclaw_units.lua", "wb");
    CHECK(fp && fputs("return 9", fp) >= 0 && !fclose(fp));
    fp = fopen("scripts/custom.lua.tmp0", "wb");
    CHECK(fp && !fclose(fp));
    CHECK(!remove("scripts/lib/espclaw_percent/init.lua"));
    CHECK(!qr_script_seed(root));
    CHECK(!strcmp(contents("scripts/espclaw_units.lua"), "return 9"));
    contents("scripts/lib/espclaw_percent/init.lua");
    CHECK(!qr_script_save(root, false, "custom", "return 1", 8));
    CHECK(qr_script_save(root, false, "custom", "return 2", 8));
    CHECK(!strcmp(contents("scripts/custom.lua"), "return 1"));
    char out[QR_SCRIPT_MAX + 1];
    memset(out, 'z', QR_SCRIPT_MAX);
    out[QR_SCRIPT_MAX] = 0;
    CHECK(!qr_script_save(root, true, "1_Custom", out, QR_SCRIPT_MAX));
    CHECK(!strcmp(contents("scripts/lib/1_Custom/init.lua"), out));
#ifndef _WIN32
    CHECK(!symlink("1_Custom", "scripts/lib/alias"));
    CHECK(qr_script_save(root, true, "alias", "x", 1));
    CHECK(!unlink("scripts/lib/alias"));
#endif
    counts[0] = counts[1] = 0;
    CHECK(!qr_script_list(root, visit, counts));
    CHECK(counts[0] == 4 && counts[1] == 4);
    CHECK(!access("scripts/custom.lua.tmp0", F_OK));
    printf("script_store: %u/%u checks PASS\n", checks, checks);
    return 0;
}
