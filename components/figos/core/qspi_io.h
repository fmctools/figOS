// The panel's QSPI link with queued window commands and pixels (qspi_io.c).
#pragma once
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"

esp_err_t qspi_io_new(spi_host_device_t host, int cs, int pclk_hz, bool queued, esp_lcd_panel_io_handle_t *out);
/// Short commands straight on the registers (only once spi_master has run a transaction on the device: the panel init).
void qspi_io_direct(esp_lcd_panel_io_handle_t io, bool on);
/// Polled mode: the bus held (the default) or let go while the panel sleeps (its APB lock with it: light sleep can
/// come). A command sent while let go takes the bus for itself.
void qspi_io_hold(esp_lcd_panel_io_handle_t io, bool on);
