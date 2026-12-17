// SPDX-License-Identifier: Apache-2.0
#include "qr_turn.h"

#include <stdlib.h>
#include <string.h>
#include "esp_vad.h"
#include "qr_audio.h"

_Static_assert(QR_AUDIO_FRAME_SAMPLES == 512, "Turn policy assumes 32 ms at 16 kHz");

struct qr_turn_vad {
    vad_handle_t handle;
    int16_t pcm[480];
};

bool qr_turn_init(qr_turn_t *turn)
{
    if (!turn) return false;
    *turn = (qr_turn_t){.vad = malloc(sizeof(*turn->vad))};
    if (!turn->vad) return false;
    turn->vad->handle = vad_create(VAD_MODE_3);
    if (turn->vad->handle) return true;
    free(turn->vad);
    turn->vad = NULL;
    return false;
}

void qr_turn_reset(qr_turn_t *turn)
{
    if (turn) *turn = (qr_turn_t){.vad = turn->vad};
}

void qr_turn_deinit(qr_turn_t *turn)
{
    if (!turn) return;
    if (turn->vad) {
        vad_destroy(turn->vad->handle);
        free(turn->vad);
    }
    *turn = (qr_turn_t){0};
}

qr_turn_result_t qr_turn_step(qr_turn_t *turn, int16_t *clean, unsigned ref_mean,
                              bool output_active, int64_t now_us)
{
    if (!turn || !turn->vad || !clean) {
        qr_turn_reset(turn);
        return QR_TURN_DROP;
    }
    unsigned sum = 0;
    for (size_t i = 0; i < QR_AUDIO_FRAME_SAMPLES; ++i) {
        sum += clean[i] < 0 ? -clean[i] : clean[i];
    }
    // ESP-SR accepts 10/20/30 ms. Classify the first 480 samples without
    // shortening the 512-sample candidate frame or changing its clock.
    memcpy(turn->vad->pcm, clean, sizeof(turn->vad->pcm));
    bool speech = vad_process(turn->vad->handle, turn->vad->pcm, 16000, 30) == VAD_SPEECH;
    return qr_turn_decide(turn, speech, sum / QR_AUDIO_FRAME_SAMPLES, ref_mean,
                          output_active, now_us);
}
