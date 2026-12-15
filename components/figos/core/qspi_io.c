// The panel's QSPI link as an esp_lcd panel IO, for the CO5300 driver and gfx's bands.
//
// ESP-IDF's SPI panel IO sends every command as two polled transactions (the opcode, then the parameters), each taking
// the bus lock and waiting for everything queued: five transactions a band and ~100 us of the sender's time each band
// (4.7 ms of a full frame, measured). Queuing them instead (spi_device_queue_trans) cost as much: ~25 us of CPU a
// transaction in the queue and its interrupt (measured, 3.75 ms a frame).
//
// So here the bus is taken once, for good (the panel is the only device on it), and every command is one polled
// transaction with its opcode, address and data phases together, a few us of CPU each. The pixels go by DMA and are
// left running: the next call waits for them first. For the caller:
//   tx_param: returns once it has been sent (CASET/RASET are 64 clocks: under a microsecond on the wire).
//   tx_color: returns as soon as the pixels have started; the pixels before them have gone by then, so the caller's
//     previous buffer is free (gfx alternates two).
// Setting "pio" "queue" uses queued transactions instead (for measuring).
#include "qspi_io.h"

#include <string.h>

#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io_interface.h"
#include "hal/spi_ll.h"
#include "hal/spi_hal.h"
#include "esp_private/spi_common_internal.h"
#include "esp_private/gdma.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

int64_t qspi_us_issue, qspi_us_wait;   // where the CPU spent its time here (the frame log)

#define RING 16

typedef struct {
    esp_lcd_panel_io_t base;
    spi_device_handle_t dev;
    SemaphoreHandle_t lock;
    bool queued;                       // the measuring mode
    bool held;                         // polled mode: the bus is ours (let go while the panel sleeps: qspi_io_hold)
    bool direct;                       // short commands on the registers (after the first transaction set the bus up)
    // polled mode: the pixel transaction left running
    spi_transaction_t px;
    bool running;
    // queued mode
    spi_transaction_t *t;              // RING of them, only when queued
    uint32_t issued, done, last_color;
    size_t max_bytes;
} qio_t;

// ----- polled -----

static void direct_finish(void);
static void finish(qio_t *q)
{
    direct_finish();
    if (!q->running) return;
    int64_t t0 = esp_timer_get_time();
    spi_device_polling_end(q->dev, portMAX_DELAY);
    qspi_us_wait += esp_timer_get_time() - t0;
    q->running = false;
}

static esp_err_t start(qio_t *q, spi_transaction_t *t)
{
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = spi_device_polling_start(q->dev, t, portMAX_DELAY);
    qspi_us_issue += esp_timer_get_time() - t0;
    if (e == ESP_OK) q->running = true;
    return e;
}

// A short command straight on the SPI peripheral's registers (its bytes in the data buffer, no DMA), while the bus is
// ours and idle: what spi_device_polling_transmit does, without its checks, locks and DMA setup (~12 us of CPU per
// command, measured; this is ~1-2 us). spi_master sets every register a transaction uses before each of its own, so
// the next pixel transaction finds the peripheral as it expects.
static volatile bool direct_running;   // a pixel transfer started by direct_px and not yet seen finished

static void direct_finish(void)
{
    if (!direct_running) return;
    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    int64_t t0 = esp_timer_get_time();
    while (!spi_ll_usr_is_done(hw)) {
        if (esp_timer_get_time() - t0 > 20000) {       // a transfer that never ends: stop it rather than spin for ever
            static int said;
            if (!said++) ESP_LOGE("qspi", "pixel transfer didn't finish in 20 ms: stopped");
            spi_ll_dma_tx_enable(hw, 0);
            gdma_reset(spi_bus_get_dma_ctx(SPI2_HOST)->tx_dma_chan);
            break;
        }
    }
    qspi_us_wait += esp_timer_get_time() - t0;
    direct_running = false;
}

static void direct_setup(spi_dev_t *hw, uint8_t op, uint32_t addr, size_t n, int lines)
{
    spi_ll_clear_int_stat(hw);
    spi_ll_master_set_line_mode(hw, (spi_line_mode_t){ .cmd_lines = 1, .addr_lines = 1, .data_lines = lines });
    spi_ll_set_dummy(hw, 0);
    spi_ll_set_mosi_bitlen(hw, n * 8);
    spi_ll_set_miso_bitlen(hw, 0);
    spi_ll_set_addr_bitlen(hw, 24);
    spi_ll_set_command_bitlen(hw, 8);
    spi_ll_set_command(hw, op, 8, false);
    spi_ll_set_address(hw, addr, 24, false);
    spi_ll_master_keep_cs(hw, 0);
}

static void direct(uint8_t op, uint32_t addr, const void *data, size_t n)
{
    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    direct_finish();
    int64_t t0 = esp_timer_get_time();
    direct_setup(hw, op, addr, n, 1);
    spi_ll_dma_tx_enable(hw, 0);
    if (n) { uint8_t b[4] = { 0 }; memcpy(b, data, n); spi_ll_write_buffer(hw, b, n * 8); }
    spi_ll_enable_mosi(hw, n > 0);
    spi_ll_enable_miso(hw, 0);
    spi_ll_apply_config(hw);
    spi_ll_user_start(hw);
    while (!spi_ll_usr_is_done(hw) && esp_timer_get_time() - t0 < 5000) { }
    qspi_us_issue += esp_timer_get_time() - t0;
}

// Pixels the same way, by the bus's own DMA channel and descriptors (as spi_master's s_spi_dma_prepare_data sets
// them up), on four lines; left running.
static void direct_px(uint8_t op, uint32_t addr, const void *data, size_t n)
{
    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    const spi_dma_ctx_t *dc = spi_bus_get_dma_ctx(SPI2_HOST);
    direct_finish();
    int64_t t0 = esp_timer_get_time();
    direct_setup(hw, op, addr, n, 4);
    spicommon_dma_desc_setup_link(dc->dmadesc_tx, data, n, false);
    gdma_reset(dc->tx_dma_chan);
    spi_hal_hw_prepare_tx(hw);
    gdma_start(dc->tx_dma_chan, (intptr_t)dc->dmadesc_tx);
    spi_ll_enable_mosi(hw, 1);
    spi_ll_enable_miso(hw, 0);
    spi_ll_apply_config(hw);
    spi_ll_user_start(hw);
    direct_running = true;
    qspi_us_issue += esp_timer_get_time() - t0;
}

// ----- queued -----

static void reap(qio_t *q)
{
    spi_transaction_t *r;
    if (spi_device_get_trans_result(q->dev, &r, portMAX_DELAY) == ESP_OK) q->done++;
}

static void wait_for(qio_t *q, uint32_t seq)
{
    if ((int32_t)(q->done - seq) >= 0) return;
    int64_t t0 = esp_timer_get_time();
    while ((int32_t)(q->done - seq) < 0) reap(q);
    qspi_us_wait += esp_timer_get_time() - t0;
}

static spi_transaction_t *next(qio_t *q)
{
    if (q->issued - q->done >= RING) reap(q);
    spi_transaction_t *t = &q->t[q->issued % RING];
    memset(t, 0, sizeof *t);
    return t;
}

static esp_err_t issue(qio_t *q, spi_transaction_t *t)
{
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = spi_device_queue_trans(q->dev, t, portMAX_DELAY);
    qspi_us_issue += esp_timer_get_time() - t0;
    if (e == ESP_OK) q->issued++;
    return e;
}

// ----- the panel IO -----

static void fill_param(spi_transaction_t *t, int lcd_cmd, const void *param, size_t size)
{
    memset(t, 0, sizeof *t);
    t->cmd = (lcd_cmd >> 24) & 0xFF;
    t->addr = lcd_cmd & 0xFFFFFF;
    t->length = size * 8;
    if (param && size && size <= 4) { t->flags = SPI_TRANS_USE_TXDATA; memcpy(t->tx_data, param, size); }
    else if (param && size) t->tx_buffer = param;      // waited for below, so the caller's buffer outlives it
}

/// The bus let go (the panel asleep) and something to send all the same (a brightness, the wake's SLPOUT): taken for
/// this call (polled mode; the queued one takes it per transaction).
static bool borrow(qio_t *q) { if (q->queued || q->held) return false; spi_device_acquire_bus(q->dev, portMAX_DELAY); return true; }
static void give_back(qio_t *q, bool b) { if (b) { finish(q); spi_device_release_bus(q->dev); } }

static esp_err_t tx_param(esp_lcd_panel_io_t *io, int lcd_cmd, const void *param, size_t size)
{
    qio_t *q = __containerof(io, qio_t, base);
    esp_err_t e;
    xSemaphoreTake(q->lock, portMAX_DELAY);
    bool b = borrow(q);
    if (q->queued) {
        uint8_t op = (lcd_cmd >> 24) & 0xFF, cmd = (lcd_cmd >> 8) & 0xFF;
        bool nowait = op == 0x02 && (cmd == 0x2A || cmd == 0x2B) && param && size <= 4;
        spi_transaction_t *t = next(q);
        fill_param(t, lcd_cmd, param, size);
        e = issue(q, t);
        if (e == ESP_OK && !nowait) wait_for(q, q->issued);
    } else if (size <= 4 && (param || !size) && q->direct) {
        finish(q);
        direct((lcd_cmd >> 24) & 0xFF, lcd_cmd & 0xFFFFFF, param, size);
        e = ESP_OK;
    } else {
        finish(q);
        spi_transaction_t t;
        fill_param(&t, lcd_cmd, param, size);
        e = start(q, &t);
        if (e == ESP_OK) finish(q);
    }
    give_back(q, b);
    xSemaphoreGive(q->lock);
    return e;
}

static esp_err_t tx_color(esp_lcd_panel_io_t *io, int lcd_cmd, const void *color, size_t size)
{
    qio_t *q = __containerof(io, qio_t, base);
    xSemaphoreTake(q->lock, portMAX_DELAY);
    bool b = borrow(q);
    uint32_t before = q->last_color;
    esp_err_t e = ESP_OK;
    const uint8_t *p = color;
    bool first = true;
    while (size && e == ESP_OK) {
        size_t n = size > q->max_bytes ? q->max_bytes : size;
        if (q->direct) {
            finish(q);
            direct_px((lcd_cmd >> 24) & 0xFF, first ? (lcd_cmd & 0xFFFFFF) : (0x3C << 8), p, n);
            p += n; size -= n; first = false;
            continue;
        }
        spi_transaction_t *t = q->queued ? next(q) : &q->px;
        if (!q->queued) { finish(q); memset(t, 0, sizeof *t); }
        t->cmd = (lcd_cmd >> 24) & 0xFF;
        // a chunk after the first continues where the last left off (Memory Write Continue)
        t->addr = first ? (lcd_cmd & 0xFFFFFF) : (0x3C << 8);
        t->flags = SPI_TRANS_MODE_QIO;
        t->length = n * 8;
        t->tx_buffer = p;
        e = q->queued ? issue(q, t) : start(q, t);
        p += n; size -= n; first = false;
    }
    if (q->queued) {
        q->last_color = q->issued;
        wait_for(q, before);                           // the pixels before these have gone: their buffer is free
    }
    give_back(q, b);
    xSemaphoreGive(q->lock);
    return e;
}

static esp_err_t rx_param(esp_lcd_panel_io_t *io, int lcd_cmd, void *param, size_t size) { return ESP_ERR_NOT_SUPPORTED; }

static esp_err_t reg_cbs(esp_lcd_panel_io_t *io, const esp_lcd_panel_io_callbacks_t *cbs, void *ctx) { return ESP_OK; }

static esp_err_t del(esp_lcd_panel_io_t *io)
{
    qio_t *q = __containerof(io, qio_t, base);
    xSemaphoreTake(q->lock, portMAX_DELAY);
    if (q->queued) wait_for(q, q->issued);
    else if (q->held) { finish(q); spi_device_release_bus(q->dev); }
    spi_bus_remove_device(q->dev);
    vSemaphoreDelete(q->lock);
    free(q->t);
    free(q);
    return ESP_OK;
}

void qspi_io_hold(esp_lcd_panel_io_handle_t io, bool on)
{
    qio_t *q = __containerof(io, qio_t, base);
    if (q->queued) return;
    xSemaphoreTake(q->lock, portMAX_DELAY);
    if (on && !q->held) spi_device_acquire_bus(q->dev, portMAX_DELAY);
    else if (!on && q->held) { finish(q); spi_device_release_bus(q->dev); }
    q->held = on;
    xSemaphoreGive(q->lock);
}

void qspi_io_direct(esp_lcd_panel_io_handle_t io, bool on) { __containerof(io, qio_t, base)->direct = on && !__containerof(io, qio_t, base)->queued; }

esp_err_t qspi_io_new(spi_host_device_t host, int cs, int pclk_hz, bool queued, esp_lcd_panel_io_handle_t *out)
{
    // in PSRAM: only the CPU reads it (the pixels go by DMA from gfx's internal bands; a command's bytes ride in the
    // transaction), and internal RAM is the scarce kind
    qio_t *q = heap_caps_calloc(1, sizeof *q, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(q, ESP_ERR_NO_MEM, "qspi", "no memory");
    spi_device_interface_config_t dc = {
        .command_bits = 8, .address_bits = 24, .mode = 0, .clock_speed_hz = pclk_hz, .spics_io_num = cs,
        .queue_size = RING, .flags = SPI_DEVICE_HALFDUPLEX,
    };
    esp_err_t e = spi_bus_add_device(host, &dc, &q->dev);
    if (e != ESP_OK) { free(q); return e; }
    spi_bus_get_max_transaction_len(host, &q->max_bytes);
    q->queued = queued;
    if (queued) q->t = heap_caps_calloc(RING, sizeof(spi_transaction_t), MALLOC_CAP_INTERNAL);
    // for good (the panel is the bus's only device), but while the panel sleeps (qspi_io_hold): a bus held keeps its
    // APB lock, and so the chip out of light sleep
    if (!queued) { spi_device_acquire_bus(q->dev, portMAX_DELAY); q->held = true; }
    q->lock = xSemaphoreCreateMutex();
    q->base = (esp_lcd_panel_io_t){ .rx_param = rx_param, .tx_param = tx_param, .tx_color = tx_color, .del = del,
                                    .register_event_callbacks = reg_cbs };
    *out = &q->base;
    return ESP_OK;
}
