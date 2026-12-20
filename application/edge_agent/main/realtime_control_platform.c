// SPDX-License-Identifier: Apache-2.0
#include "realtime_control_platform.h"

#if !defined(ESP_PLATFORM) && !defined(QR_SCRIPT_DATA_STORE)
#error "The production control adapter requires the data store owner"
#endif

#include "claw_paths.h"
#include "data_store.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

static SemaphoreHandle_t backend_mutex;

void s31_control_init(void)
{
    static StaticSemaphore_t storage;
    backend_mutex = xSemaphoreCreateMutexStatic(&storage);
}

static bool backend_lock(void)
{
    return backend_mutex && xSemaphoreTake(backend_mutex, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void backend_unlock(void)
{
    xSemaphoreGive(backend_mutex);
}

// Published once at boot, before transport tasks start. An incomplete seed
// must never make a partially populated workspace writable through the CLI.
static char scripts[48];

const char *s31_seed_defaults(void)
{
    scripts[0] = 0;
    if (!data_store_ready()) return "storage_unavailable";
    if (claw_paths_join(CLAW_PATH_DATA, "scripts", scripts, sizeof(scripts)) != ESP_OK) {
        scripts[0] = 0;
        return "storage_path_failed";
    }
    const char *error = qr_script_seed(scripts);
    if (error) scripts[0] = 0;
    return error;
}

static const char *workspace(const char **root)
{
    if (!scripts[0] || !data_store_ready()) return "storage_unavailable";
    *root = scripts;
    return NULL;
}

static bool device_code(char code[65])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t input[sizeof("esp-claw/control/v1") + 6] = "esp-claw/control/v1";
    uint8_t digest[32];
    size_t length;
    if (esp_efuse_mac_get_default(input + sizeof(input) - 6) != ESP_OK ||
        psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, input, sizeof(input), digest, sizeof(digest),
                         &length) != PSA_SUCCESS || length != sizeof(digest)) return false;
    for (size_t i = 0; i < length; ++i) {
        code[2 * i] = hex[digest[i] >> 4];
        code[2 * i + 1] = hex[digest[i] & 15];
    }
    code[64] = 0;
    return true;
}

static const char *shared_code(void)
{
    static char code[65];
    if (!backend_lock()) return NULL;
    // The shared identity is immutable after the first successful derivation.
    bool ready = code[0] || device_code(code);
    backend_unlock();
    return ready ? code : NULL;
}

bool s31_control_open(control_session_t *s, control_transport_t transport,
                      bool authorized, control_send_t send, void *ctx)
{
    if (!s || !authorized || !send || (unsigned)transport > CONTROL_WIFI) {
        control_close(s);
        return false;
    }
    const control_ops_t ops = {
        .device_code = shared_code(), .workspace = workspace, .send = send, .ctx = ctx,
    };
    return control_open(s, transport, ops.device_code != NULL, &ops);
}

#if defined(S31_WAVE3) && S31_WAVE3
bool s31_control_prepare_usb(control_session_t *s)
{
    if (!s) return false;
    control_close(s);
    s->transport = CONTROL_USB;
    s->ops.device_code = shared_code();
    s->ops.workspace = workspace;
    return s->ops.device_code != NULL;
}
#endif
