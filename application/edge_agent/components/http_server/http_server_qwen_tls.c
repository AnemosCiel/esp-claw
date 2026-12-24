/* SPDX-License-Identifier: Apache-2.0 */
#include "http_server_priv.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "psa/crypto.h"

static const char *TAG = "qwen_https";
static const char *IDENTITY_NS = "qwen_https";
static const char *IDENTITY_KEY = "identity_v1";

// Only the serialized server lifecycle owns this handle. Concurrent HTTP(S)
// status handlers read the flag, never the handle or partially registered routes.
static httpd_handle_t s_https;
static atomic_bool s_ready;

typedef struct {
    uint16_t cert_len;
    uint16_t key_len;
    uint8_t cert[768];
    uint8_t key[192];
} identity_t;

static bool generate_identity(identity_t *id)
{
    const char *name = "CN=ESP-Claw local configuration";
    unsigned char serial[16];
    unsigned char ap_ip[] = {192, 168, 4, 1};
    mbedtls_x509_san_list san = {0};
    san.node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
    san.node.san.unstructured_name.p = ap_ip;
    san.node.san.unstructured_name.len = sizeof(ap_ip);

    bool ok = false;
    psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    mbedtls_pk_context key;
    mbedtls_x509write_cert crt;
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&crt);
    psa_set_key_type(&attrs, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attrs, 256);
    psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attrs, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    if (psa_generate_key(&attrs, &key_id) != PSA_SUCCESS ||
        mbedtls_pk_copy_from_psa(key_id, &key) != 0 ||
        psa_generate_random(serial, sizeof(serial)) != PSA_SUCCESS) {
        goto cleanup;
    }
    serial[0] = (serial[0] & 0x7f) | 1;
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &key);
    // Provisioning must work before Wi-Fi or SNTP is available.
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial)) != 0 ||
        mbedtls_x509write_crt_set_subject_name(&crt, name) != 0 ||
        mbedtls_x509write_crt_set_issuer_name(&crt, name) != 0 ||
        mbedtls_x509write_crt_set_validity(&crt, "20240101000000", "20491231235959") != 0 ||
        mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) != 0 ||
        mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) != 0 ||
        mbedtls_x509write_crt_set_subject_alternative_name(&crt, &san) != 0) {
        goto cleanup;
    }

    // Both DER writers return a byte count, with the encoding at the end.
    int cert_len = mbedtls_x509write_crt_der(&crt, id->cert, sizeof(id->cert));
    int key_len = mbedtls_pk_write_key_der(&key, id->key, sizeof(id->key));
    if (cert_len > 0 && key_len > 0) {
        id->cert_len = (uint16_t)cert_len;
        id->key_len = (uint16_t)key_len;
        memmove(id->cert, id->cert + sizeof(id->cert) - cert_len, cert_len);
        memmove(id->key, id->key + sizeof(id->key) - key_len, key_len);
        mbedtls_platform_zeroize(id->key + key_len, sizeof(id->key) - key_len);
        ok = true;
    }
cleanup:
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&key);
    psa_destroy_key(key_id);
    psa_reset_key_attributes(&attrs);
    return ok;
}

static bool valid_identity(const identity_t *id)
{
    if (!id->cert_len || id->cert_len > sizeof(id->cert) ||
        !id->key_len || id->key_len > sizeof(id->key)) {
        return false;
    }
    mbedtls_x509_crt cert;
    mbedtls_pk_context key;
    mbedtls_x509_crt_init(&cert);
    mbedtls_pk_init(&key);
    bool valid = mbedtls_x509_crt_parse_der(&cert, id->cert, id->cert_len) == 0 &&
                 mbedtls_pk_parse_key(&key, id->key, id->key_len, NULL, 0) == 0 &&
                 mbedtls_pk_check_pair(&cert.pk, &key) == 0;
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&cert);
    return valid;
}

static esp_err_t load_identity(identity_t *id)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    nvs_handle_t ns;
    esp_err_t err = nvs_open(IDENTITY_NS, NVS_READWRITE, &ns);
    if (err != ESP_OK) {
        return err;
    }
    // A single blob keeps the certificate and key consistent across power loss.
    // Never silently replace an existing identity on corruption or an I/O error.
    size_t len = sizeof(*id);
    err = nvs_get_blob(ns, IDENTITY_KEY, id, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = generate_identity(id) && valid_identity(id)
              ? nvs_set_blob(ns, IDENTITY_KEY, id, sizeof(*id)) : ESP_FAIL;
        if (err == ESP_OK) {
            err = nvs_commit(ns);
        }
    } else if (err == ESP_OK && (len != sizeof(*id) || !valid_identity(id))) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    nvs_close(ns);
    return err;
}

static bool fingerprint(const identity_t *id, char out[96])
{
    const char digits[] = "0123456789ABCDEF";
    uint8_t digest[32];
    size_t len = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, id->cert, id->cert_len, digest,
                         sizeof(digest), &len) != PSA_SUCCESS || len != sizeof(digest)) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        out[i * 3] = digits[digest[i] >> 4];
        out[i * 3 + 1] = digits[digest[i] & 15];
        out[i * 3 + 2] = i + 1 < len ? ':' : '\0';
    }
    return true;
}

bool http_server_qwen_tls_ready(void)
{
    return atomic_load(&s_ready);
}

esp_err_t http_server_qwen_tls_stop(void)
{
    atomic_store(&s_ready, false);
    if (!s_https) {
        return ESP_OK;
    }
    esp_err_t err = httpd_ssl_stop(s_https);
    if (err == ESP_OK) {
        s_https = NULL;
    }
    return err;
}

esp_err_t http_server_qwen_tls_start(void)
{
    if (s_https) {
        return ESP_ERR_INVALID_STATE;
    }
    identity_t *id = heap_caps_calloc(1, sizeof(*id), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!id) {
        return ESP_ERR_NO_MEM;
    }
    char sha256[96];
    esp_err_t err = load_identity(id);
    if (err == ESP_OK && !fingerprint(id, sha256)) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        httpd_ssl_config_t config = HTTPD_SSL_CONFIG_DEFAULT();
        config.transport_mode = HTTPD_SSL_TRANSPORT_SECURE;
        config.port_secure = 443;
        config.httpd.ctrl_port = HTTP_SERVER_CTRL_PORT + 1;
        config.httpd.stack_size = 12288;
        config.httpd.max_uri_handlers = 10; // 3 assets, status + restart, 2 Qwen settings, Wi-Fi save + scan, profile
#if CONFIG_QWEN_REALTIME_ONLY && defined(S31_WAVE4) && S31_WAVE4 == 1
        config.httpd.max_uri_handlers += 3; // Volume GET and POST, connection probe
#endif
        config.httpd.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        config.httpd.max_open_sockets = 2;
        config.servercert = id->cert;
        config.servercert_len = id->cert_len;
        config.prvtkey_pem = id->key;
        config.prvtkey_len = id->key_len;
        // IDF 6.1.1 copies both DER buffers into the HTTPS transport context.
        err = httpd_ssl_start(&s_https, &config);
    }
    mbedtls_platform_zeroize(id, sizeof(*id));
    free(id);
    if (err != ESP_OK) {
        return err;
    }
    if (http_server_register_assets_routes(s_https) != ESP_OK ||
        http_server_register_status_routes(s_https) != ESP_OK ||
        http_server_register_qwen_routes(s_https) != ESP_OK) {
        http_server_qwen_tls_stop();
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "HTTPS certificate SHA-256: %s", sha256);
    atomic_store(&s_ready, true);
    return ESP_OK;
}
