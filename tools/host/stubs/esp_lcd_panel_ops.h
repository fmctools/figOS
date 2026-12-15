#pragma once
#include "esp_err.h"
#include "esp_lcd_types.h"
/// Host: copies the band (RGB565, bytes swapped as the CO5300 wants) into the host panel (src/board_host.c).
esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0, int x1, int y1, const void *data);
