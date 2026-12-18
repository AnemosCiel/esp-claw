// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string.h>

// These slots are shared by QRP1 style records and QRA2 interruption audio.
// Changing their order would require migrating both formats.
typedef enum {
    QR_VOICE_MOMO = 0,
    QR_VOICE_CICI = 1,
    QR_VOICE_TINA = 2,
    QR_VOICE_COUNT = 3
} qr_voice_id_t;

#define QR_VOICE_NAMES { [QR_VOICE_MOMO] = "Momo", [QR_VOICE_CICI] = "Cici", [QR_VOICE_TINA] = "Tina" }

// Configuration and standalone audio validation do not link profile storage.
static inline qr_voice_id_t qr_voice_id(const char *name)
{
    static const char *const names[QR_VOICE_COUNT] = QR_VOICE_NAMES;
    if (name) {
        for (unsigned i = 0; i < QR_VOICE_COUNT; ++i) {
            if (!strcmp(name, names[i])) return (qr_voice_id_t)i;
        }
    }
    return QR_VOICE_COUNT;
}
