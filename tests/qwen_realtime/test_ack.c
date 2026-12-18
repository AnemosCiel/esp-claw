// SPDX-License-Identifier: Apache-2.0
// Synthetic firmware image supplied by test_ack.py. No device or speech service.
#include "qr_ack.h"
#include "qr_adpcm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t image[60 * 1024 + 1];
static size_t image_size;
static unsigned checks;
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "ack line %d: %s\n", __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
    ++checks; \
} while (0)

const uint8_t *ack_blob(size_t *bytes)
{
    *bytes = image_size;
    return image;
}

static void check_invalid(void)
{
    int16_t pcm[] = {42, 42, 42, 42};
    CHECK(!qr_ack_samples("Momo"));
    CHECK(!qr_ack_samples("Tina"));
    qr_ack_render("Momo", pcm, 4, 0);
    CHECK(!memcmp(pcm, (int16_t[4]){0}, sizeof(pcm)));
}

static void check_clip(const char *voice, size_t raw, FILE *output)
{
    static int16_t pcm[19200 + 16], by_block[19200];
    size_t total = qr_ack_samples(voice);
    CHECK(total == (raw + 255) / 256 * 256 && total <= 19200);
    memset(pcm, 0x5e, sizeof(pcm));
    qr_ack_render(voice, pcm, total + 16, 0);
    for (size_t pos = 0; pos < total; pos += 256) {
        qr_ack_render(voice, by_block + pos, 256, pos);
    }
    CHECK(!memcmp(pcm, by_block, total * sizeof(*pcm)));
    int16_t slice[513];
    qr_ack_render(voice, slice, 513, 251);
    CHECK(!memcmp(slice, pcm + 251, sizeof(slice)));
    CHECK(!memcmp(pcm + raw, (int16_t[271]){0}, (total + 16 - raw) * sizeof(*pcm)));
    qr_ack_render(voice, slice, 513, SIZE_MAX);
    CHECK(!memcmp(slice, (int16_t[513]){0}, sizeof(slice)));
    CHECK(fwrite(pcm, sizeof(*pcm), raw, output) == raw);
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    CHECK(qr_adpcm_blocks(SIZE_MAX) == SIZE_MAX / QR_ADPCM_FRAME + 1);
    memcpy(image, "QRA0", 4);
    image_size = 4;
    check_invalid();
    FILE *input = fopen(argv[1], "rb");
    CHECK(input);
    image_size = fread(image, 1, sizeof(image), input);
    CHECK(feof(input) && image_size >= 10 && !fclose(input));
    FILE *output = fopen(argv[2], "wb");
    CHECK(output);
    static const char *const voices[] = {"Momo", "Cici", "Tina"};
    for (unsigned i = 0; i < 3; ++i) {
        size_t raw = image[4 + 2 * i] + 256u * image[5 + 2 * i];
        CHECK(raw >= 1280 && raw <= 19200);
        check_clip(voices[i], raw, output);
    }
    CHECK(!fclose(output));
    CHECK(!qr_ack_samples(NULL) && !qr_ack_samples("momo"));
    CHECK(!qr_ack_samples("Serena") && !qr_ack_samples(""));
    --image_size;
    check_invalid();
    image_size += 2;
    check_invalid();
    --image_size;
    image[0] ^= 1;
    check_invalid();
    image[0] ^= 1;
    uint8_t last_high = image[9];
    image[9] = 0xff;
    check_invalid();
    image[9] = last_high;
    image[image_size - 132 + 2] = 89;
    CHECK(!qr_ack_samples("Momo"));
    image[image_size - 132 + 2] = 0;

    // Known IMA vector, independent of the Python encoder. Low nibble first.
    memset(image + 10, 0, 132);
    image[14] = 0x70;
    image[15] = 0x8f;
    int16_t first[5];
    qr_ack_render("Momo", first, 5, 0);
    CHECK(!memcmp(first, (int16_t[]){0, 0, 11, -19, -23}, sizeof(first)));
    uint8_t encoded[QR_ADPCM_BLOCK];
    qr_adpcm_encode(encoded, first, 5);
    CHECK(!memcmp(encoded, image + 10, sizeof(encoded)));
    qr_adpcm_encode(encoded, (int16_t[]){INT16_MIN, INT16_MAX, INT16_MIN}, 3);
    CHECK(!memcmp(encoded, (uint8_t[132]){0, 0x80, 88, 0, 0xf7}, sizeof(encoded)));
    qr_adpcm_encode(encoded, (int16_t[]){-1}, 1);
    CHECK(!memcmp(encoded, (uint8_t[132]){0xff, 0xff}, sizeof(encoded)));
    image[13] = 1;
    CHECK(!qr_ack_samples("Momo"));
    qr_ack_render("Momo", first, 5, 0);
    CHECK(!memcmp(first, (int16_t[5]){0}, sizeof(first)));
    image[13] = 0;
    image[12] = 88;
    image[14] = 0xf7;
    qr_ack_render("Momo", first, 4, 0);
    CHECK(first[1] == INT16_MAX && first[3] == INT16_MIN);
    printf("%u\n", checks);
    return 0;
}
