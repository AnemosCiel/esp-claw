// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

// MultiNet7 CN uses tone-free Mandarin syllables. Only playback interrupts use this registry.
static const struct {
    int id;
    const char *syllables;
} qr_wake_words[] = {
    {1, "deng yi xia"},
    {2, "zan ting"},
    {3, "ting yi xia"},
};

enum { QR_WAKE_WORD_COUNT = sizeof(qr_wake_words) / sizeof(qr_wake_words[0]) };

static inline bool qr_wake_matches(int id)
{
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        if (id == qr_wake_words[i].id) return true;
    }
    return false;
}
