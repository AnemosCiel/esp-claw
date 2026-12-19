// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_cli.h"
#include "sdkconfig.h"

#if CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "realtime_control_platform.h"

static int usb_fd;

static bool send_line(void *ctx, const char *line, size_t len)
{
    (void)ctx;
    return write(usb_fd, line, len) == (ssize_t)len;
}

static void cli_worker(void *arg)
{
    control_session_t *session = arg;
    bool active = false;
    for (;;) {
        char c;
        ssize_t received = read(usb_fd, &c, 1);
        int status = errno;
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (received != 1) {
            if (active && (received == 0 || status != EWOULDBLOCK)) {
                control_close(session);
                active = false;
            } else if (active) {
                control_feed(session, NULL, 0, now);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (!active) active = s31_control_open(session, CONTROL_USB, true, send_line, NULL);
        if (active) active = control_feed(session, &c, 1, now);
    }
}

void realtime_lua_cli_start(void)
{
    // Secondary VFS already owns the FIFO. Without an installed driver its
    // O_NONBLOCK path only polls the absent ring buffer. Normal single-byte
    // reads poll the FIFO directly and return EWOULDBLOCK when empty.
    usb_fd = open("/dev/secondary", O_RDWR);
    control_session_t *session = heap_caps_calloc(1, sizeof(*session), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    // FAT writes require an internal stack. No storage access before a request.
    if (usb_fd >= 0 && session &&
        xTaskCreate(cli_worker, "control_usb", 6144, session, 1, NULL) == pdPASS) return;
    free(session);
    if (usb_fd >= 0) close(usb_fd);
    ESP_LOGW("lua_files", "Local USB file commands unavailable");
}
#else
void realtime_lua_cli_start(void) {}
#endif
