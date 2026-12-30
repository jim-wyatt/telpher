// Stand-in for esp_codec_dev.h, Espressif's driver for sound chips, on the PC
// tests (see test/stubs/stubs.h): what voice.c uses. The test fakes the functions.
#pragma once

#include <stdint.h>

#define ESP_CODEC_DEV_OK 0
typedef struct audio_codec_data_if_t audio_codec_data_if_t;
typedef struct audio_codec_ctrl_if_t audio_codec_ctrl_if_t;
typedef struct audio_codec_if_t audio_codec_if_t;
typedef enum { ESP_CODEC_DEV_TYPE_IN = 1, ESP_CODEC_DEV_TYPE_OUT } esp_codec_dev_type_t;
typedef struct {
    esp_codec_dev_type_t dev_type;
    const audio_codec_if_t *codec_if;
    const audio_codec_data_if_t *data_if;
} esp_codec_dev_cfg_t;
typedef struct {
    uint8_t bits_per_sample, channel;
    uint32_t sample_rate;
} esp_codec_dev_sample_info_t;
typedef void *esp_codec_dev_handle_t;

esp_codec_dev_handle_t esp_codec_dev_new(esp_codec_dev_cfg_t *config);
int esp_codec_dev_open(esp_codec_dev_handle_t dev, esp_codec_dev_sample_info_t *fs);
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t dev, float db);
int esp_codec_dev_read(esp_codec_dev_handle_t dev, void *data, int len); // waits for len bytes
int esp_codec_dev_close(esp_codec_dev_handle_t dev);
void esp_codec_dev_delete(esp_codec_dev_handle_t dev);
