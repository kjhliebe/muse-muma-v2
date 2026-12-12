/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * SpotPear Muma v2 (sp-esp32-s3-1.54-muma, touch version): ESP32-S3R8
 * (16 MB flash, 8 MB octal PSRAM), a 1.54" 240x240 ST7789 IPS panel on
 * 4-wire SPI with its backlight on GPIO42 active low, CST816 touch on its own
 * I2C bus, an ES8311 codec with an NS4150B amplifier enable on GPIO46 on a
 * second I2C bus, an addressable status LED on GPIO48 (unused), BOOT on
 * GPIO0, and a microSD slot (unused). USB is the chip's own USB
 * Serial/JTAG (303a:1001).
 *
 * Pins and the panel's setup come from SpotPear's own board support for this
 * model in xiaozhi-esp32 (main/boards/sp-esp32-s3-1.54-muma/config.h and
 * sp-esp32-s3-1.54-muma.cc, added by Spotpear), read against the vendor's
 * pin table at
 * https://spotpear.com/wiki/ESP32-S3-AI-1.54-inch-LCD-Display-TouchScreen-N16R8-muma-DeepSeek.html
 * (TFT_* and TP_* lines). The panel is a 240x240 part on an ST7789, whole:
 * no gap, no mirror, no axis swap, and inverted colour because it is IPS
 * (the vendor's example sets the same, 0xBB = 0x38 for VCOM). The board does
 * not follow the Waveshare ESP32-S3-Touch-LCD-1.54 pin map, so nothing here
 * is taken from that board.
 *
 * The codec's bus is separate from the touch controller's: ES8311 answers on
 * GPIO15/14 (I2C0) and the CST816 on GPIO11/7 (I2C1), as the vendor's board
 * code brings them up. One duplex I2S bus carries both directions, clocked
 * from the codec's MCLK pin. No PMU, battery gauge or software power switch
 * is documented for this model, so there is no battery meter and Settings
 * has no Power off.
 */
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "muse_audio.h"   /* MUSE_AUDIO_RATE */
#include "muse_board.h"
#include "muse_lvgl_hold.h"   /* every pause bounded (muse_lvgl_hold.h) */
#include "muse_mem.h"     /* MUSE_UI_CORE, MUSE_UI_PRIORITY */

static const char *TAG = "board";

#define LCD_RES 240
#define LCD_HOST SPI3_HOST
#define LCD_SCLK GPIO_NUM_4
#define LCD_MOSI GPIO_NUM_2
#define LCD_CS GPIO_NUM_5
#define LCD_DC GPIO_NUM_47
#define LCD_RST GPIO_NUM_38
#define LCD_BL GPIO_NUM_42     /* active low: the vendor drives it to 0 to light */
#define LCD_PCLK_HZ (40 * 1000 * 1000)

/* Two of these: one draws while the other goes out over SPI. 240 px wide and
 * RGB565, so 40 lines are 19 KB; two of them fit beside Wi-Fi's and the
 * codec's DMA memory on an S3 with PSRAM. */
#define DRAW_BUF_LINES 40

#define BOOT_GPIO GPIO_NUM_0

/* Touch: a CST816 on its own bus, polled from its interrupt line. */
#define TOUCH_SDA GPIO_NUM_11
#define TOUCH_SCL GPIO_NUM_7
#define TOUCH_RST GPIO_NUM_6
#define TOUCH_INT GPIO_NUM_12

/* Codec: ES8311 on a second bus, one duplex I2S bus, amplifier on GPIO46. */
#define CODEC_SDA GPIO_NUM_15
#define CODEC_SCL GPIO_NUM_14
#define I2S_MCLK GPIO_NUM_16
#define I2S_BCLK GPIO_NUM_9
#define I2S_WS GPIO_NUM_45
#define I2S_DOUT GPIO_NUM_8      /* the ESP32's output: the codec's DSDIN */
#define I2S_DIN GPIO_NUM_10      /* the ESP32's input: the codec's ASDOUT */
#define PA_EN GPIO_NUM_46        /* NS4150B enable, active high */

#define BL_LEDC_MODE LEDC_LOW_SPEED_MODE
#define BL_LEDC_CHANNEL LEDC_CHANNEL_0
#define BL_LEDC_TIMER LEDC_TIMER_0
#define BL_LEDC_RES LEDC_TIMER_10_BIT
#define BL_DUTY_MAX ((1u << 10) - 1u)

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static i2c_master_bus_handle_t s_touch_i2c;
static i2c_master_bus_handle_t s_codec_i2c;
static muse_gpio_button_t s_boot;

static esp_err_t init(void)
{
    /* The backlight is active low on this board, so LEDC inverts the pin and a
     * duty of 0 holds it high: fully off until the panel is up. */
    const ledc_timer_config_t timer = {
        .speed_mode = BL_LEDC_MODE,
        .duty_resolution = BL_LEDC_RES,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer");
    const ledc_channel_config_t channel = {
        .gpio_num = LCD_BL,
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_LEDC_CHANNEL,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = 1,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "backlight channel");

    /* The amplifier enable starts low: nothing reaches the speaker until the
     * codec opens and esp_codec_dev drives its PA pin. */
    const gpio_config_t pa = {
        .pin_bit_mask = 1ULL << PA_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&pa), TAG, "amp pin");
    gpio_set_level(PA_EN, 0);

    /* The codec's own I2C bus. Brought up here, before anything opens the
     * codec, so audio_init only has to talk to the chip. */
    const i2c_master_bus_config_t codec_bus = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = CODEC_SDA,
        .scl_io_num = CODEC_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&codec_bus, &s_codec_i2c), TAG, "codec i2c");

    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_boot, BOOT_GPIO), TAG, "boot button");
    s_boot.pressed = gpio_get_level(BOOT_GPIO) == 0;
    return ESP_OK;
}

/* Brings up the CST816 on its own bus and hands LVGL its input device.
 * Failure is not fatal: BOOT still talks and confirms pairing, and the board
 * can be set up over BLE, but Settings would be out of reach. */
static esp_err_t touch_start(lv_display_t *disp, lv_indev_t **out)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = TOUCH_SDA,
        .scl_io_num = TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_touch_i2c), TAG, "touch i2c");

    const esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_touch_i2c, &io_cfg, &io), TAG, "touch io");

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_RES,
        .y_max = LCD_RES,
        .rst_gpio_num = TOUCH_RST,
        .int_gpio_num = TOUCH_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    esp_lcd_touch_handle_t tp = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_cst816s(io, &tp_cfg, &tp), TAG, "cst816");

    const esp_lv_adapter_touch_config_t touch_cfg =
        ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, tp);
    *out = esp_lv_adapter_register_touch(&touch_cfg);
    ESP_RETURN_ON_FALSE(*out, ESP_FAIL, TAG, "register touch");
    ESP_LOGI(TAG, "touch: CST816 at 0x15 on I2C1 (%d/%d)", TOUCH_SDA, TOUCH_SCL);
    return ESP_OK;
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    *touch = NULL;

    const spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCLK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = GPIO_NUM_NC,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = LCD_RES * DRAW_BUF_LINES * (int)sizeof(uint16_t),
    };
    if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "spi bus");
        return NULL;
    }
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = LCD_CS,
        .dc_gpio_num = LCD_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 32,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io) != ESP_OK) {
        ESP_LOGE(TAG, "panel io");
        return NULL;
    }
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel) != ESP_OK) {
        ESP_LOGE(TAG, "st7789");
        return NULL;
    }
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);   /* an IPS panel: INVON */
    esp_lcd_panel_disp_on_off(s_panel, true);
    /* The vendor's example also sets VCOM (0xBB = 0x38) after init. It is a
     * contrast tweak the driver's default leaves alone; the panel is usable
     * without it, and writing it here would need the vendor init table. */

    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_core_id = MUSE_UI_CORE;
    adapter_cfg.task_priority = MUSE_UI_PRIORITY;
    if (esp_lv_adapter_init(&adapter_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "lv adapter");
        return NULL;
    }
    const esp_lv_adapter_display_config_t disp_cfg = {
        .panel = s_panel,
        .panel_io = s_io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = LCD_RES,
            .ver_res = LCD_RES,
            .buffer_height = DRAW_BUF_LINES,
            /* Internal DMA RAM, as on the Waveshare 1.9: 40-line buffers of a
             * 240 px panel leave PSRAM to the avatar and the decoder. */
            .use_psram = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    if (!disp || esp_lv_adapter_start() != ESP_OK) {
        ESP_LOGE(TAG, "lv display");
        return NULL;
    }
    if (touch_start(disp, touch) != ESP_OK) {
        ESP_LOGW(TAG, "no touch: BOOT still talks, Settings are unreachable");
        *touch = NULL;
    }
    return disp;
}

static bool display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

static void set_brightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    /* The pin is inverted in init(), so 0 % holds it high: fully off. */
    ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, (uint32_t)pct * BL_DUTY_MAX / 100);
    ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL);
}

static void panel_sleep(bool sleep)
{
    esp_lcd_panel_disp_sleep(s_panel, sleep);   /* SLPIN/SLPOUT; GRAM is kept */
}

static void display_pause(bool pause)
{
    muse_lvgl_hold(MUSE_LVGL_HOLD_SCREEN, pause);
}

/* One button, so it is the talk button: push-to-talk and pairing
 * confirmation, with the on-screen microphone beside it. */
static unsigned poll_buttons(void)
{
    return muse_gpio_button_poll(&s_boot);
}

static void wait_buttons(int timeout_ms)
{
    muse_gpio_button_t *const buttons[] = {&s_boot};
    muse_gpio_buttons_wait(buttons, 1, timeout_ms);
}

/* One ES8311 does both directions over a duplex I2S bus, MCLK from its pin,
 * and the NS4150B amplifier on GPIO46. */
static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), TAG, "i2s rx on");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_0,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = s_codec_i2c,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && ctrl_if && gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");

    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = PA_EN,                 /* the NS4150B is enabled high */
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
    };
    const audio_codec_if_t *codec = es8311_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec, ESP_FAIL, TAG, "ES8311 not responding");

    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data_if };
    esp_codec_dev_cfg_t in_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = codec, .data_if = data_if };
    *spk = esp_codec_dev_new(&out_cfg);
    *mic = esp_codec_dev_new(&in_cfg);
    ESP_RETURN_ON_FALSE(*spk && *mic, ESP_FAIL, TAG, "codec dev");
    ESP_LOGI(TAG, "audio: ES8311 on I2C0 (%d/%d), duplex I2S0, amp on %d",
             CODEC_SDA, CODEC_SCL, PA_EN);
    return ESP_OK;
}

static const muse_board_t s_board = {
    .name = "SpotPear Muma v2",
    .width = LCD_RES,
    .height = LCD_RES,
    .round = false,             /* a square 240x240 IPS panel */
    .touch = true,
    .diagonal_in = 1.54f,
    .touch_talk = true,         /* hold the on-screen microphone, or BOOT */
    .talk_button = "boot",
    /* The BOOT button is on the top edge, left of the screen. */
    .talk_hint = { LV_ALIGN_TOP_LEFT, 8, 8 },
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = esp_lv_adapter_unlock,
    .set_brightness = set_brightness,
    .panel_sleep = panel_sleep,
    .display_pause = display_pause,
    .audio_init = audio_init,
    .mic_slot = 0,              /* one mic, on the left slot */
    .poll_buttons = poll_buttons,
    .wait_buttons = wait_buttons,
    .read_power = NULL,         /* no documented battery gauge */
    /* No .power_off: the PWR key is the board's own power switch and no
     * software power-off or verified wake path is documented. */
};

/* Home Link's app_main starts Muse with this board (main/main.c). */
const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
