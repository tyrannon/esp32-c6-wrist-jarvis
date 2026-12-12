#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_codec_dev.h"
#include "esp_err.h"
#define BSP_I2S_MCLK 19
#define BSP_I2S_SCLK 20
#define BSP_I2S_LCLK 22
#define BSP_I2S_DOUT 23
#define BSP_I2S_DSIN 21
#define BSP_SPIFFS_MOUNT_POINT "/spiffs"
typedef struct { int mclk, bclk, ws, dout, din; } i2s_gpio_t;
typedef struct { int clk_cfg; int slot_cfg; i2s_gpio_t gpio_cfg; } i2s_std_config_t;
#define I2S_STD_CLK_DEFAULT_CONFIG(r) (r)
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(a, b) 0
#define I2S_DATA_BIT_WIDTH_16BIT 16
#define I2S_SLOT_MODE_STEREO 2
esp_err_t bsp_audio_init(const i2s_std_config_t *c);
esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void);
esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void);
