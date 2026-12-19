// SPDX-License-Identifier: Apache-2.0
// Isolated, single-use Wave 1 bench. No NVS, network, product filesystem or OTA API writes.
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "esp_flash.h"
#include "esp_flash_chips/esp_flash_types.h"
#include "esp_mmu_map.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/spi_flash_hal.h"
#include "soc/spi_mem_struct.h"
#include "w1_audio.h"
#include "w1_bdl.h"
#include "w1_log.h"
#include "w1_lua.h"

#if CONFIG_SPI_FLASH_AUTO_SUSPEND && !CONFIG_SPIRAM_XIP_FROM_PSRAM
#define MODE "suspend"
#elif CONFIG_SPIRAM_XIP_FROM_PSRAM && !CONFIG_SPI_FLASH_AUTO_SUSPEND
#define MODE "xip"
#else
#error Select exactly one flash strategy
#endif

enum { BASE = 0xfb0000, SIZE = 0x40000, SECTOR = 4096, PAGE = 256 };
static uint8_t sector[SECTOR];
static bool log_failed;

void w1_log(const char *fmt, ...)
{
    char line[640];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= sizeof(line)) {
        log_failed = true;
        return;
    }
    line[n++] = '\n';
    for (int i = 0; i < n;) {
        int wrote = usb_serial_jtag_write_bytes(line + i, n - i, pdMS_TO_TICKS(200));
        if (wrote <= 0) {
            log_failed = true;
            break;
        }
        i += wrote;
    }
}

// Never echo input. Reject NULs and discard the whole of an oversized frame.
static int64_t read_line(char line[48], int64_t timeout_us)
{
    int64_t deadline = esp_timer_get_time() + timeout_us;
    size_t n = 0;
    bool invalid = false;
    while (esp_timer_get_time() < deadline) {
        char c;
        if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(20)) != 1) {
            continue;
        }
        if (c == '\n') {
            int64_t stamp = esp_timer_get_time();
            line[n] = '\0';
            return invalid || stamp > deadline ? -1 : stamp;
        }
        if (!c || n == 47) {
            invalid = true;
        } else {
            line[n++] = c;
        }
    }
    return -1;
}

int64_t w1_wait_kill(void)
{
    char line[48];
    int64_t stamp = read_line(line, 3000000);
    return stamp > 0 && !strcmp(line, "kill-all") ? stamp : -1;
}

static bool erased(const esp_partition_t *p)
{
    for (size_t off = 0; off < SIZE; off += sizeof(sector)) {
        if (esp_partition_read(p, off, sector, sizeof(sector)) != ESP_OK) {
            return false;
        }
        for (size_t i = 0; i < sizeof(sector); ++i) {
            if (sector[i] != 0xff) {
                return false;
            }
        }
    }
    return true;
}

static const esp_partition_t *preflight(void)
{
    uint32_t id, flash_size;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running || running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1 ||
        running->address != 0x520000 || running->size != 0x500000 ||
        esp_flash_read_id(NULL, &id) != ESP_OK || id != 0x464018 ||
        esp_flash_get_physical_size(NULL, &flash_size) != ESP_OK || flash_size != 0x1000000) {
        return NULL;
    }
    const esp_partition_t *data = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                          ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    if (!data || data->address != 0xcaa000 || data->size != 0x300000) {
        return NULL;
    }
    // IDF 6.1.1 esp_partition_next() releases the iterator at end of list.
    // Only the early exit still owns a live iterator.
    unsigned count = 0;
    for (esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY,
            ESP_PARTITION_SUBTYPE_ANY, NULL); it; it = esp_partition_next(it)) {
        const esp_partition_t *part = esp_partition_get(it);
        if (part->address >= BASE || part->size > BASE - part->address) {
            esp_partition_iterator_release(it);
            return NULL;
        }
        ++count;
    }
    const esp_partition_t *p = NULL;
    if (count != 7 || esp_partition_register_external(NULL, BASE, SIZE, "w1scratch",
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, &p) != ESP_OK || !p) {
        return NULL;
    }
    if (p->flash_chip != esp_flash_default_chip || !erased(p)) {
        esp_partition_deregister_external(p);
        return NULL;
    }
    return p;
}

static unsigned peak(unsigned a, unsigned b)
{
    return a > b ? a : b;
}

// Force demand reads even when the audio loop fits in cache. This rodata is
// entirely synthetic and belongs to this test app, including in the XIP build.
static const uint8_t traffic[128 * 1024] = {0x5a};

// Read-only 1 kHz core-1 observer. Delay fields are controller settings, not
// wire timings. The flash writer owns the hardware event counters below.
static struct {
    unsigned ticks, gap, seen, enabled, checks;
    SemaphoreHandle_t finished;
    atomic_bool stop;
} probe;

static void sample_mspi(void *arg)
{
    int64_t last = esp_timer_get_time();
    while (!atomic_load(&probe.stop)) {
        int64_t now = esp_timer_get_time();
        probe.gap = peak(probe.gap, now - last);
        last = now;
        ++probe.ticks;
        probe.seen += SPIMEM1.sus_status.flash_sus;
        spi1_mem_c_flash_sus_ctrl_reg_t ctrl = SPIMEM1.flash_sus_ctrl;
        probe.enabled |= ctrl.flash_pes_en && ctrl.pes_per_en;
        probe.checks |= ctrl.pes_end_en && ctrl.per_end_en;
        (void)((const volatile uint8_t *)traffic)[(probe.ticks * 2112u) % sizeof(traffic)];
        vTaskDelay(1);
    }
    xSemaphoreGive(probe.finished);
    vTaskDelete(NULL);
}

// SPI1_MEM_C_INT_RAW bits 1/0 latch successful PES/PER completion. Clear
// just those two bits before each isolated operation and verify the clear.
// Each pair counts an operation with >=1 cycle, not the number of commands.
static unsigned erase_pairs, prog_pairs, clear_bad;

static void start_window(void)
{
#if CONFIG_SPI_FLASH_AUTO_SUSPEND
    SPIMEM1.int_clr.val = 3;
    clear_bad += (SPIMEM1.int_raw.val & 3) != 0;
#endif
}

static bool in_psram(void *ptr)
{
    esp_paddr_t paddr;
    mmu_target_t target;
    return esp_mmu_vaddr_to_paddr(ptr, &paddr, &target) == ESP_OK && target == MMU_TARGET_PSRAM0;
}

static bool finish_mspi(unsigned initial)
{
    atomic_store(&probe.stop, true);
    if (!xSemaphoreTake(probe.finished, pdMS_TO_TICKS(1000))) {
        return false;
    }
    vSemaphoreDelete(probe.finished);
    const spi_flash_hal_context_t *hal = (const void *)esp_flash_default_chip->host;
    unsigned mhz = hal->freq_mhz, pes = SPIMEM1.flash_sus_cmd.flash_pes_command;
    unsigned per = SPIMEM1.sus_status.flash_per_command;
    unsigned rd = SPIMEM1.flash_sus_cmd.wait_pesr_command;
    unsigned mask = SPIMEM1.flash_sus_ctrl.pesr_end_msk;
    unsigned ds = SPIMEM1.ctrl1.cs_hold_dly_res, dr = SPIMEM1.ctrl1.cs_hold_dly_per;
    unsigned us = SPIMEM1.sus_status.flash_pes_dly_128 ? 128 : 4;
    unsigned ur = SPIMEM1.sus_status.flash_per_dly_128 ? 128 : 4;
    unsigned raw = SPIMEM1.int_raw.val & 3;
    bool ok = probe.ticks && mhz;
    bool text_xip = in_psram((void *)sample_mspi), ro_xip = in_psram((void *)traffic);
#if CONFIG_SPI_FLASH_AUTO_SUSPEND
    bool proof = !clear_bad && (erase_pairs || prog_pairs) && !text_xip && !ro_xip;
    ok = ok && probe.enabled && probe.checks && pes == 0x75 && per == 0x7a && rd == 0x35 &&
         mask == 0x80 && ds * us >= 50 * mhz && dr * ur >= 50 * mhz;
#else
    bool proof = text_xip && ro_xip;
#endif
    w1_log("W1 PROOF erase_pairs=%u prog_pairs=%u clear_bad=%u xip_text=%u xip_ro=%u ok=%u",
           erase_pairs, prog_pairs, clear_bad, text_xip, ro_xip, proof);
    ok &= proof;
    w1_log("W1 MSPI mhz=%u pes=%02x per=%02x rd=%02x mask=%02x delay_s=%u delay_r=%u "
           "unit_s=%u unit_r=%u enabled=%u checks=%u raw0=%u raw1=%u ticks=%u gap_us=%u "
           "sus_seen=%u ok=%u", mhz, pes, per, rd, mask, ds, dr, us, ur,
           probe.enabled, probe.checks, initial, raw, probe.ticks, probe.gap, probe.seen, ok);
    return ok;
}

static bool flash_stress(const esp_partition_t *p)
{
    unsigned initial = SPIMEM1.int_raw.val & 3;
    probe.finished = xSemaphoreCreateBinary();
    if (!probe.finished || xTaskCreatePinnedToCore(sample_mspi, "w1_mspi", 3072, NULL, 12,
                                                   NULL, 1) != pdPASS) {
        if (probe.finished) {
            vSemaphoreDelete(probe.finished);
        }
        return false;
    }
    unsigned sectors = 0, pages = 0, erase_us = 0, prog_us = 0;
    bool good = true;
    uint8_t check[PAGE];
    int64_t start = esp_timer_get_time();
    for (unsigned off = 0; off < SIZE && good; off += SECTOR) {
        start_window();
        int64_t t = esp_timer_get_time();
        good = esp_partition_erase_range(p, off, SECTOR) == ESP_OK;
        erase_us = peak(erase_us, esp_timer_get_time() - t);
#if CONFIG_SPI_FLASH_AUTO_SUSPEND
        erase_pairs += (SPIMEM1.int_raw.val & 3) == 3;
#endif
        sectors += good;
        for (unsigned i = 0; i < SECTOR && good; i += PAGE) {
            for (unsigned j = 0; j < PAGE; ++j) {
                sector[j] = (uint8_t)(j ^ (off / SECTOR) ^ (i / PAGE));
            }
            start_window();
            t = esp_timer_get_time();
            good = esp_partition_write(p, off + i, sector, PAGE) == ESP_OK;
            prog_us = peak(prog_us, esp_timer_get_time() - t);
#if CONFIG_SPI_FLASH_AUTO_SUSPEND
            prog_pairs += (SPIMEM1.int_raw.val & 3) == 3;
#endif
            good = good && esp_partition_read(p, off + i, check, PAGE) == ESP_OK &&
                   !memcmp(check, sector, PAGE);
            pages += good;
        }
        vTaskDelay(1);
    }
    unsigned span = esp_timer_get_time() - start;
    bool mspi_ok = finish_mspi(initial);
    w1_log("W1 FLASH sectors=%u pages=%u erase_us=%u prog_us=%u span_us=%u ok=%u",
           sectors, pages, erase_us, prog_us, span, good);
    return good && mspi_ok;
}

static bool clear_test_data(const esp_partition_t *p)
{
    for (unsigned off = 0; off < SIZE; off += SECTOR) {
        if (esp_partition_erase_range(p, off, SECTOR) != ESP_OK) {
            return false;
        }
        vTaskDelay(1);
    }
    return erased(p);
}

static void run_once(const esp_partition_t *p)
{
    bool lua = w1_lua_run() == ESP_OK;
    bool kill = w1_kill_fixture() == ESP_OK;
    esp_err_t start = w1_audio_start();
    bool audio = start == ESP_OK;
    bool bdl = false;
    bool scratch_ok;
    if (audio) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        audio &= w1_audio_report("baseline") == ESP_OK;
        audio &= flash_stress(p);
        vTaskDelay(pdMS_TO_TICKS(300));
        audio &= w1_audio_report("flash") == ESP_OK;
        if (clear_test_data(p)) {
            bdl = w1_bdl_run(p) == ESP_OK;
        }
        // The initial blank check and write guard cover this exact region.
        // Restore it even after a partial stress write or failed BDL case.
        scratch_ok = clear_test_data(p);
        vTaskDelay(pdMS_TO_TICKS(300));
        audio &= w1_audio_report("bdl") == ESP_OK;
        audio &= w1_audio_stop() == ESP_OK;
    } else {
        w1_log("W1 AUDIO_START rc=%x", (unsigned)start);
        scratch_ok = erased(p);
    }
    w1_log("W1 SCRATCH ok=%u", scratch_ok);
    w1_log("W1 DONE audio=%u bdl=%u lua=%u kill=%u ok=%u", audio, bdl, lua, kill,
           audio && bdl && lua && kill && scratch_ok && !log_failed);
}

void app_main(void)
{
    usb_serial_jtag_driver_config_t config = {.rx_buffer_size = 512, .tx_buffer_size = 4096};
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) {
        return;
    }
    const esp_partition_t *p = preflight();
    char line[48], expected[48];
    for (;;) {
        if (read_line(line, 5000000) < 0 || strcmp(line, "W1 HELLO")) {
            continue;
        }
        if (!p) {
            w1_log("W1 PREFLIGHT ok=0");
            continue;
        }
        // The challenge prevents a stale command or old log starting another run.
        unsigned nonce = esp_random();
        snprintf(expected, sizeof(expected), "W1 RUN %08x", nonce);
        w1_log("W1 READY mode=" MODE " jedec=464018 nonce=%08x blank=1", nonce);
        if (read_line(line, 3000000) > 0 && !strcmp(line, expected) && !log_failed && erased(p)) {
            run_once(p);
            esp_partition_deregister_external(p);
            return;
        }
    }
}
