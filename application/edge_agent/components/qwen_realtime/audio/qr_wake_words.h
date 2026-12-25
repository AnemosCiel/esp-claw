// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

// MultiNet7 CN uses tone-free Mandarin syllables. The wake phrase is voice-independent.
static const struct {
    int id;
    const char *syllables;
    bool interrupt;
} qr_wake_words[] = {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    {1, "deng yi xia", true},
    {2, "zan ting", true},
    {3, "ting yi xia", true},
#else
    {1, "da xiao jie", false},
    {2, "deng yi xia", true},
    {3, "zan ting", true},
    {4, "ting yi xia", true},
#endif
};

enum { QR_WAKE_WORD_COUNT = sizeof(qr_wake_words) / sizeof(qr_wake_words[0]) };

static inline bool qr_wake_matches(int count, const int *ids, bool interrupt)
{
    if (count <= 0 || !ids) return false;
    // Never fall back to a lower-ranked phrase from a different mode.
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        if (ids[0] == qr_wake_words[i].id) return interrupt == qr_wake_words[i].interrupt;
    }
    return false;
}
