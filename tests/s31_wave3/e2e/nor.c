// SPDX-License-Identifier: Apache-2.0
// Use the exact partition geometry, NOR bit transitions, IDF block device,
// VFS registration and guarded DATA mount from the Wave 2 fixture.
#define main wave2_mount_main
#include "test_mount.c"
#undef main

void nor_load(void)
{
    scenario = "e2e"; // No Wave 2 fault injections.
    FILE *input = fopen("case.bin", "rb");
    CHECK(input && fread(flash, 1, SIZE, input) == SIZE && fgetc(input) == EOF && !ferror(input));
    CHECK(fclose(input) == 0);
}

void nor_stats(void)
{
    printf("{\"erases\":%u,\"writes\":%u,\"programmed\":%u,\"syncs\":%u}\n",
           erases, writes, programmed, txn_syncs());
}

void nor_save(void)
{
    // The store is idle. Snapshot exactly what made it to NOR, with no
    // unmount, writeback or reconstruction of files in the test harness.
    CHECK(!injected);
    if (data_store_volume_ready()) {
        CHECK(registered && mounted && wl && published == 1);
    } else {
        CHECK(!registered && !mounted && !raw && !wl && !published);
    }
    FILE *output = fopen("after.bin", "wb");
    CHECK(output && fwrite(flash, 1, SIZE, output) == SIZE && fclose(output) == 0);
    nor_stats();
}
