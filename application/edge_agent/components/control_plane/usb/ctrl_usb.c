// SPDX-License-Identifier: Apache-2.0
#include "ctrl_usb.h"

#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <stdlib.h>
#include <string.h>
#include "freertos/idf_additions.h"

enum { RX_BYTES = 8192, TX_BYTES = 1024 };

static void ctrl_rx(void *arg)
{
    ctrl_link_t *link = arg;
    uint8_t bytes[256];
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    bool connected = false;
    for (;;) {
        // Always drain the ISR ring, even when no command/response slot is
        // free. SOF detects cable loss, not closing a terminal on the PC;
        // every device.info therefore also establishes a fresh session.
        int n = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 1);
        bool online = n >= 0 && usb_serial_jtag_is_connected();
        if (online) {
            ctrl_link_feed(link, bytes, (size_t)n, (uint32_t)(esp_timer_get_time() / 1000));
        } else if (connected) {
            ctrl_link_disconnect(link);
        }
        connected = online;
        if (n < 0) vTaskDelay(1);
    }
}

static int usb_write(void *ctx, const char *data, size_t len)
{
    const int64_t *start = ctx;
    if (!usb_serial_jtag_is_connected() || esp_timer_get_time() - *start > 400000) return -1;
    int n = usb_serial_jtag_write_bytes(data, len, 1);
    // Acceptance into the driver ring alone does not mean a USB transfer
    // completed. Bound outstanding data to a single chunk. Never resend bytes
    // accepted by the driver if waiting for their completion times out.
    if (n > 0 && usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(30) + 1) != ESP_OK) return -1;
    return n;
}

typedef struct { unsigned session; char *line; } usb_line_t;
static QueueHandle_t pending;
static ctrl_link_t *usb_link;

void ctrl_usb_post(unsigned session, const char *json)
{
    if (!usb_link || !usb_serial_jtag_is_connected()) return;
    unsigned current = ctrl_link_session(usb_link);
    if (session && session != current) return;
    size_t len = strlen(json);
    usb_line_t msg = {current, malloc(len + 2)};
    if (!msg.line) return;
    memcpy(msg.line, json, len);
    memcpy(msg.line + len, "\n", 2);
    if (!xQueueSend(pending, &msg, 0)) free(msg.line);
}

static void ctrl_tx(void *arg)
{
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
        // Keep NDJSON lines indivisible. At every line boundary pending
        // safety ACKs take precedence, even when normal replies are queued.
        int64_t start = esp_timer_get_time();
        if (ctrl_link_transmit(arg, usb_write, &start)) continue;
        usb_line_t msg;
        if (xQueueReceive(pending, &msg, 1)) {
            ctrl_link_tx_line(arg, msg.session, msg.line, usb_write, &start);
            free(msg.line);
        }
    }
}

static void ctrl_cmd(void *arg)
{
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
        if (!ctrl_link_command(arg)) vTaskDelay(1);
    }
}

bool ctrl_usb_start(ctrl_link_t *link)
{
    usb_serial_jtag_driver_config_t config = {
        .rx_buffer_size = RX_BYTES, .tx_buffer_size = TX_BYTES,
    };
    if (!link || usb_serial_jtag_is_driver_installed() ||
        usb_serial_jtag_driver_install(&config) != ESP_OK) return false;

    TaskHandle_t rx = NULL, tx = NULL, cmd = NULL;
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    // All workers block before using the link. Roll back on the installing
    // core without racing a live reader, writer or command.
    pending = xQueueCreate(8, sizeof(usb_line_t));
    if (!pending || xTaskCreatePinnedToCoreWithCaps(ctrl_rx, "ctrl_rx", 6144, link, 14, &rx, 0, internal) != pdPASS ||
        xTaskCreatePinnedToCoreWithCaps(ctrl_tx, "ctrl_tx", 4096, link, 5, &tx, 0, internal) != pdPASS ||
        xTaskCreatePinnedToCoreWithCaps(ctrl_cmd, "ctrl_cmd", 32768, link, 3, &cmd, 0, psram) != pdPASS) {
        if (rx) vTaskDeleteWithCaps(rx);
        if (tx) vTaskDeleteWithCaps(tx);
        if (cmd) vTaskDeleteWithCaps(cmd);
        if (pending) vQueueDelete(pending);
        usb_serial_jtag_driver_uninstall();
        return false;
    }
    usb_link = link;
    xTaskNotifyGive(cmd);
    xTaskNotifyGive(tx);
    xTaskNotifyGive(rx);
    return true;
}
