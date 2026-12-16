// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

// MultiNet7 CN uses tone-free Mandarin syllables, including for the Momo alias.
static const struct {
    int id;
    const char *syllables;
} qr_wake_words[] = {
    {1, "mo tu"},
    {2, "mo mo"},
    {3, "deng yi xia"},
    {4, "zan ting"},
    {5, "ting yi xia"},
};

enum { QR_WAKE_WORD_COUNT = sizeof(qr_wake_words) / sizeof(qr_wake_words[0]) };

static inline bool qr_wake_matches(int count, const int *ids, bool interrupt)
{
    if (count <= 0 || !ids) return false;
    // Never fall back to a lower-ranked phrase from a different mode.
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        if (ids[0] == qr_wake_words[i].id) return interrupt == (ids[0] >= 3);
    }
    return false;
}
