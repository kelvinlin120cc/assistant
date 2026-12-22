// SPDX-License-Identifier: Apache-2.0

#include "app_display.h"

#include "bsp/esp_mosaico.h"
#include "esp_check.h"
#include "esp_log.h"

#include "app_audio_bridge.h"
#include "sdkconfig.h"

static const char *TAG = "gsp_board";

/** Render-task stack for the ui_apps bundle.
 *
 *  Both scenes draw bundled TTF faces (up to 92 px), a six-row list and a full
 *  soft keyboard. esp-gsp's 12288-byte default applies here because the faces
 *  are packed at build time rather than attached at runtime, and that default
 *  overflowed twice: "A stack overflow in task esp_gsp" (see the crash records
 *  under .gateway/state/artifacts). Size for the heaviest scene, not for the
 *  status page. */
#define APP_DISPLAY_RENDER_STACK_BYTES 32768U

static esp_err_t board_display_init(esp_display_present_target_config_t *out_target)
{
    ESP_RETURN_ON_FALSE(out_target != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "present target is null");

    const bsp_display_config_t config = BSP_DISPLAY_DEFAULT_CONFIG();
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(bsp_display_new(&config, &panel), TAG,
                        "initialize CO5300");
    ESP_RETURN_ON_FALSE(panel != NULL && bsp_display_get_panel_io() != NULL,
                        ESP_ERR_INVALID_STATE, TAG, "panel/io missing");

    *out_target = (esp_display_present_target_config_t) {
        .hw = {
            .panel = panel,
            .io = bsp_display_get_panel_io(),
            .panel_type = ESP_DISPLAY_PRESENT_PANEL_IO,
            .input_pixel_format = ESP_DISPLAY_PRESENT_PIXEL_FORMAT_RGB565,
            .rotation = ESP_DISPLAY_PRESENT_ROTATE_0,
            .swap_bytes = true,
#if CONFIG_BSP_CO5300_ENABLE_TE
            .te_enabled = true,
            .te_sync = {
                .gpio_num = BSP_LCD_TE,
                .bus_freq_hz = BSP_LCD_PIXEL_CLOCK_HZ,
                .data_lines = BSP_LCD_DATA_WIDTH,
            },
#endif
        },
        .fb = {
            .mode = ESP_DISPLAY_PRESENT_MODE_AUTO,
        },
    };
    const char *te_mode = "off";
    int te_gpio = -1;
#if CONFIG_BSP_CO5300_ENABLE_TE
    te_mode = "on";
    te_gpio = BSP_LCD_TE;
#endif
    ESP_LOGI(TAG, "GSP present target %dx%d RGB565 TE=%s GPIO=%d",
             BSP_LCD_H_RES, BSP_LCD_V_RES, te_mode, te_gpio);
    return ESP_OK;
}

static esp_err_t board_touch_init(esp_lcd_touch_handle_t *out_touch)
{
    ESP_RETURN_ON_FALSE(out_touch != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "touch output is null");
    const esp_err_t err = bsp_touch_new(BSP_LCD_ROTATION_DEFAULT, out_touch);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch unavailable (%s); continuing without it",
                 esp_err_to_name(err));
        *out_touch = NULL;
        return ESP_OK;
    }
    return ESP_OK;
}

/* Left-edge volume gesture. GSP owns the touch interrupt callback, but
 * esp_lcd_touch also calls process_coordinates on every read and GSP leaves it
 * alone, so this is the one safe hook for watching raw touches without taking
 * input away from the scene. A drag starting in the left 60px changes volume:
 * moving up raises it, down lowers it, 12px per step. */
static bool s_vol_gesture_active;
static uint16_t s_vol_gesture_y;
static int s_vol_gesture_base;
static bool s_raw_touch_prev;
static esp_lcd_touch_handle_t s_touch_handle;

static void volume_gesture_coordinates(esp_lcd_touch_handle_t tp, uint16_t *x,
                                       uint16_t *y, uint16_t *strength,
                                       uint8_t *point_num, uint8_t max_point_num) {
    (void)tp; (void)strength; (void)max_point_num;
    const bool touched = point_num != NULL && *point_num > 0;
    if (touched != s_raw_touch_prev) {
        s_raw_touch_prev = touched;
        if (touched) {
            ESP_LOGI(TAG, "raw touch press %u,%u", (unsigned)x[0], (unsigned)y[0]);
        } else {
            ESP_LOGI(TAG, "raw touch release");
        }
    }
    if (!touched) {
        s_vol_gesture_active = false;
        return;
    }
    const uint16_t px = x[0];
    const uint16_t py = y[0];
    if (px >= 60) { s_vol_gesture_active = false; return; }
    if (!s_vol_gesture_active) {
        s_vol_gesture_active = true;
        s_vol_gesture_y = py;
        s_vol_gesture_base = app_audio_bridge_get_volume();
        return;
    }
    const int delta = (int)s_vol_gesture_y - (int)py;
    if (delta >= 12 || delta <= -12) {
        s_vol_gesture_base += delta / 12;
        if (s_vol_gesture_base < 0) s_vol_gesture_base = 0;
        if (s_vol_gesture_base > 100) s_vol_gesture_base = 100;
        s_vol_gesture_y = py;
        (void)app_audio_bridge_set_volume(s_vol_gesture_base);
        ESP_LOGI(TAG, "volume gesture -> %d%%", s_vol_gesture_base);
    }
}

esp_err_t app_display_init(esp_gsp_esp_lcd_config_t *out_config)
{
    ESP_RETURN_ON_FALSE(out_config != NULL, ESP_ERR_INVALID_ARG, TAG, "output is null");
    esp_gsp_esp_lcd_config_t config = ESP_GSP_ESP_LCD_CONFIG_INIT();
    /* Size the render task for the heaviest scene before the first frame; a
     * zero field would take esp-gsp's 12288-byte default and overflow. */
    config.task_stack_size = APP_DISPLAY_RENDER_STACK_BYTES;
    config.task_stack_size_freetype = APP_DISPLAY_RENDER_STACK_BYTES;
    /* Diagnostic: log rendered fps every 5 s. */
    config.perf_log = true;
    /* CO5300 QSPI requires both the X origin and width in multiples of 4 pixels.
     * GSP defaults to no expansion; the BSP rounder only covers LVGL. */
    config.render_alignment = (esp_display_present_render_alignment_t) {
        .x_pixels = 4,
        .width_pixels = 4,
    };
    ESP_RETURN_ON_ERROR(board_display_init(&config.display), TAG, "display initialization");
    ESP_RETURN_ON_ERROR(board_touch_init(&config.touch), TAG, "touch initialization");
    if (config.touch != NULL) {
        config.touch->config.process_coordinates = volume_gesture_coordinates;
        s_touch_handle = config.touch;
        /* GSP's interrupt-driven touch reader can stop delivering samples after
         * a scene switch on this board. The application polls this handle and
         * injects logical pointers instead; keep the handle out of GSP so the
         * INT callback stays unclaimed and there is only one reader. */
        config.touch = NULL;
    }
    *out_config = config;
    return ESP_OK;
}

esp_lcd_touch_handle_t app_display_get_touch(void)
{
    return s_touch_handle;
}
