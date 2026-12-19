/*
 * INA226 power monitor driver - see include/ina226.h for the overview.
 *
 * Used by main/board.c only. The ESP_RETURN_ON_ERROR / ESP_RETURN_ON_FALSE
 * macros (esp_check.h) log a message and return the error code at once if a
 * step fails, so each function stops at the first problem.
 */
#include "ina226.h"

#include <stdlib.h>

#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "ina226";

// A transfer that takes longer than this has failed. 400 kHz is I2C's
// common "fast mode", which the chip handles.
#define I2C_TIMEOUT_MS 50
#define I2C_SPEED_HZ   400000

#define SHUNT_LSB_V 2.5e-6f  /* datasheet: 2.5 uV per bit  */
#define BUS_LSB_V   1.25e-3f /* datasheet: 1.25 mV per bit */

struct ina226_dev_t {
    i2c_master_dev_handle_t dev;
    float current_lsb; /* amps per bit of the CURRENT register */
};

/* ---------------------------------------------------------------------------
 * Register access: every INA226 register is 16 bits, most significant byte first.
 * ------------------------------------------------------------------------- */
esp_err_t ina226_read_reg(ina226_handle_t ina, uint8_t reg, uint16_t *val)
{
    ESP_RETURN_ON_FALSE(ina && val, ESP_ERR_INVALID_ARG, TAG, "bad args");
    uint8_t rx[2];
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(ina->dev, &reg, 1, rx, 2, I2C_TIMEOUT_MS),
                        TAG, "read 0x%02x", reg);
    *val = (uint16_t)((rx[0] << 8) | rx[1]);
    return ESP_OK;
}

esp_err_t ina226_write_reg(ina226_handle_t ina, uint8_t reg, uint16_t val)
{
    ESP_RETURN_ON_FALSE(ina, ESP_ERR_INVALID_ARG, TAG, "bad args");
    const uint8_t tx[3] = {reg, (uint8_t)(val >> 8), (uint8_t)val};
    return i2c_master_transmit(ina->dev, tx, sizeof(tx), I2C_TIMEOUT_MS);
}

/* ---------------------------------------------------------------------------
 * Setup
 * ------------------------------------------------------------------------- */
esp_err_t ina226_configure(ina226_handle_t ina, ina226_avg_t avg, ina226_conv_time_t bus_ct,
                           ina226_conv_time_t shunt_ct, ina226_mode_t mode)
{
    // Bit 14 is reserved and reads as 1; we keep it that way.
    uint16_t cfg = (uint16_t)(0x4000 | (avg << 9) | (bus_ct << 6) | (shunt_ct << 3) | mode);
    return ina226_write_reg(ina, INA226_REG_CONFIG, cfg);
}

esp_err_t ina226_calibrate(ina226_handle_t ina, float shunt_ohms, float max_current_a,
                           uint16_t *cal_out)
{
    ESP_RETURN_ON_FALSE(ina && shunt_ohms > 0 && max_current_a > 0, ESP_ERR_INVALID_ARG, TAG,
                        "bad args");
    // The current register is a signed 16-bit number, so its full scale is
    // 2^15 steps. Pick the step size so max_current_a just fits:
    //   current_lsb = I_max / 32768        (8.192 A -> 0.25 mA per bit)
    //   CAL = 0.00512 / (current_lsb * R)  (datasheet equation 1 -> 4096)
    float lsb = max_current_a / 32768.0f;
    float cal = 0.00512f / (lsb * shunt_ohms);
    ESP_RETURN_ON_FALSE(cal >= 1.0f && cal <= 32767.0f, ESP_ERR_INVALID_ARG, TAG,
                        "calibration %.1f out of range", (double)cal);

    uint16_t cal_reg = (uint16_t)(cal + 0.5f);
    ESP_RETURN_ON_ERROR(ina226_write_reg(ina, INA226_REG_CALIBRATION, cal_reg), TAG, "cal");
    ina->current_lsb = lsb;
    if (cal_out) {
        *cal_out = cal_reg;
    }
    return ESP_OK;
}

esp_err_t ina226_new(i2c_master_bus_handle_t bus, uint8_t address,
                     const ina226_config_t *cfg, ina226_handle_t *out)
{
    ESP_RETURN_ON_FALSE(bus && cfg && out, ESP_ERR_INVALID_ARG, TAG, "bad args");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, address, I2C_TIMEOUT_MS), TAG,
                        "no device answering at 0x%02x", address);

    ina226_handle_t ina = calloc(1, sizeof(*ina));
    ESP_RETURN_ON_FALSE(ina, ESP_ERR_NO_MEM, TAG, "no memory");

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &ina->dev);
    if (err != ESP_OK) {
        free(ina);
        return err;
    }

    // Make sure it really is an INA226 before we write anything to it.
    uint16_t mfg = 0, die = 0;
    err = ina226_read_reg(ina, INA226_REG_MANUFACTURER_ID, &mfg);
    if (err == ESP_OK) {
        err = ina226_read_reg(ina, INA226_REG_DIE_ID, &die);
    }
    if (err == ESP_OK && (mfg != 0x5449 || die != 0x2260)) {
        ESP_LOGE(TAG, "0x%02x is not an INA226 (mfg 0x%04x, die 0x%04x)", address, mfg, die);
        err = ESP_ERR_NOT_FOUND;
    }
    if (err == ESP_OK) {
        err = ina226_configure(ina, cfg->averaging, cfg->bus_conv_time, cfg->shunt_conv_time,
                               cfg->mode);
    }
    if (err == ESP_OK) {
        err = ina226_calibrate(ina, cfg->shunt_ohms, cfg->max_current_a, NULL);
    }
    if (err != ESP_OK) {
        i2c_master_bus_rm_device(ina->dev);
        free(ina);
        return err;
    }
    *out = ina;
    return ESP_OK;
}

esp_err_t ina226_del(ina226_handle_t ina)
{
    ESP_RETURN_ON_FALSE(ina, ESP_ERR_INVALID_ARG, TAG, "bad args");
    esp_err_t err = i2c_master_bus_rm_device(ina->dev);
    free(ina);
    return err;
}

float ina226_current_lsb(ina226_handle_t ina)
{
    return ina ? ina->current_lsb : 0.0f;
}

/* ---------------------------------------------------------------------------
 * Measurements
 * ------------------------------------------------------------------------- */
esp_err_t ina226_read_bus_voltage(ina226_handle_t ina, float *volts)
{
    uint16_t raw;
    ESP_RETURN_ON_ERROR(ina226_read_reg(ina, INA226_REG_BUS_V, &raw), TAG, "bus");
    *volts = raw * BUS_LSB_V;
    return ESP_OK;
}

esp_err_t ina226_read_shunt_voltage(ina226_handle_t ina, float *volts)
{
    uint16_t raw;
    ESP_RETURN_ON_ERROR(ina226_read_reg(ina, INA226_REG_SHUNT_V, &raw), TAG, "shunt");
    *volts = (int16_t)raw * SHUNT_LSB_V; // two's complement: current can flow both ways
    return ESP_OK;
}

esp_err_t ina226_read_current(ina226_handle_t ina, float *amps)
{
    uint16_t raw;
    ESP_RETURN_ON_ERROR(ina226_read_reg(ina, INA226_REG_CURRENT, &raw), TAG, "current");
    *amps = (int16_t)raw * ina->current_lsb;
    return ESP_OK;
}

esp_err_t ina226_read_power(ina226_handle_t ina, float *watts)
{
    uint16_t raw;
    ESP_RETURN_ON_ERROR(ina226_read_reg(ina, INA226_REG_POWER, &raw), TAG, "power");
    *watts = raw * 25.0f * ina->current_lsb; // power LSB is fixed at 25 x current LSB
    return ESP_OK;
}
