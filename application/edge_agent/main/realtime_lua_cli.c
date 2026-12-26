// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_cli.h"

#if defined(S31_WAVE3) && S31_WAVE3
#include <stdio.h>
#include <string.h>
#include "engine.h"
#include "claw_cli.h"
#include "realtime_control_platform.h"
#include "s31_runtime.h"

static void reset_upload(void *ctx)
{
    control_session_t *s = ctx;
    memset(&s->upload, 0, sizeof(s->upload));
}

static bool receive_cli(unsigned session, const char *line, size_t len)
{
    if (!claw_cli_recognizes(line)) return false;
    claw_cli_submit(claw_cli_route(CLI_USB, session), line, len);
    return true;
}

static void closed(unsigned session)
{
    claw_cli_disconnect(claw_cli_route(CLI_USB, session));
}

static const char *command(void *ctx, unsigned session, uint32_t epoch, char *line, char *out, size_t cap)
{
    control_session_t *s = ctx;
    if (claw_cli_recognizes(line)) {
        cJSON *result = claw_cli_dispatch(claw_cli_route(CLI_USB, session), line, NULL);
        bool ok = result && cJSON_PrintPreallocated(result, out, cap, false);
        cJSON_Delete(result);
        return ok ? NULL : "RESPONSE_TOO_LARGE";
    }
    if (s31_runtime_command_at(epoch, line, out, cap)) return NULL;
    const char *error = lua_command_at(epoch, &s->upload, line, s->ops.workspace, out, cap);
    if (error) snprintf(out, cap, "{\"error\":\"%s\"}", error);
    return NULL;
}

bool s31_usb_attach(ctrl_link_t *link, control_session_t *session, ctrl_metrics_fn metrics)
{
    if (!link || !s31_control_prepare_usb(session)) return false;
    return ctrl_link_init(link, &(ctrl_link_ops_t){
        .ctx = session, .device_code = session->ops.device_code,
        .epoch = engine_epoch, .kill = engine_kill_all, .quiescent = engine_quiescent,
        .cli = receive_cli, .closed = closed, .reset = reset_upload, .command = command, .metrics = metrics,
    });
}

#ifdef ESP_PLATFORM
#include "ctrl_usb.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "qr_diag.h"
#include "sdkconfig.h"

#if !CONFIG_ESP_CONSOLE_UART_DEFAULT || !CONFIG_ESP_CONSOLE_SECONDARY_NONE
#error "S31 native USB requires UART0 logs with secondary console disabled"
#endif

static void metrics(ctrl_metrics_t *out)
{
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    qr_diag_t current;
    qr_interrupt_totals_t totals;
    qr_diag_snapshot(&current, &totals);
    *out = (ctrl_metrics_t){
        .internal_free = heap_caps_get_free_size(internal),
        .internal_min = heap_caps_get_minimum_free_size(internal),
        .internal_largest = heap_caps_get_largest_free_block(internal),
        .psram_free = heap_caps_get_free_size(psram),
        .psram_min = heap_caps_get_minimum_free_size(psram),
        .dropped_frames = current.dropped_frames,
        .max_gap_ms = current.max_gap_ms,
        .stalls = totals.stalls, .overflows = totals.overflows,
    };
}

static void usb_send(uint32_t source, const char *json)
{
    ctrl_usb_post(source >> 4, json);
}

void realtime_lua_cli_start(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    control_session_t *session = heap_caps_calloc(1, sizeof(*session), caps);
    ctrl_link_t *link = heap_caps_calloc(1, ctrl_link_size(), caps);
    if (s31_usb_attach(link, session, metrics) && ctrl_usb_start(link)) {
        claw_cli_bind(CLI_USB, usb_send);
        return;
    }
    heap_caps_free(link);
    heap_caps_free(session);
    ESP_LOGW("ctrl_usb", "Local USB control unavailable");
}
#endif
#else
void realtime_lua_cli_start(void) {}
#endif
