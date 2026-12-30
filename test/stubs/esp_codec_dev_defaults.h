// Stand-in for esp_codec_dev_defaults.h on the PC tests (see esp_codec_dev.h
// here): how the sound chip is reached, and the ES7210, the microphones' chip.
#pragma once

#include <stdint.h>

#include "esp_codec_dev.h"

typedef struct {
    uint8_t port;
    void *rx_handle, *tx_handle;
} audio_codec_i2s_cfg_t;
typedef struct {
    uint8_t port, addr;
    void *bus_handle;
} audio_codec_i2c_cfg_t;
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;
} es7210_codec_cfg_t;
#define ES7210_CODEC_DEFAULT_ADDR 0x80

const audio_codec_data_if_t *audio_codec_new_i2s_data(audio_codec_i2s_cfg_t *config);
const audio_codec_ctrl_if_t *audio_codec_new_i2c_ctrl(audio_codec_i2c_cfg_t *config);
const audio_codec_if_t *es7210_codec_new(es7210_codec_cfg_t *config);
int audio_codec_delete_codec_if(const audio_codec_if_t *codec);
int audio_codec_delete_ctrl_if(const audio_codec_ctrl_if_t *ctrl);
int audio_codec_delete_data_if(const audio_codec_data_if_t *data);
