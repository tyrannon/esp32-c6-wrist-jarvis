#pragma once
#include <stdint.h>
typedef void *esp_codec_dev_handle_t;
typedef struct { uint32_t sample_rate; uint8_t channel; uint8_t bits_per_sample; } esp_codec_dev_sample_info_t;
#define ESP_CODEC_DEV_OK 0
int esp_codec_dev_open(esp_codec_dev_handle_t h, esp_codec_dev_sample_info_t *fs);
int esp_codec_dev_close(esp_codec_dev_handle_t h);
int esp_codec_dev_read(esp_codec_dev_handle_t h, void *d, int len);
int esp_codec_dev_write(esp_codec_dev_handle_t h, void *d, int len);
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t h, float db);
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t h, int vol);
