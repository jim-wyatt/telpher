/*
 * INA226 current / voltage / power monitor driver (Texas Instruments),
 * for ESP-IDF's i2c_master API.
 *
 * How the chip works, in one paragraph:
 *   A small "shunt" resistor sits in series with the current you want to
 *   measure. The INA226 measures the tiny voltage across it (Ohm's law:
 *   I = V_shunt / R_shunt) and, separately, the "bus" voltage on its VBUS pin.
 *   Given a calibration value it also does the multiplication for you and
 *   reports current (A) and power (W) directly.
 *
 * On the Tab5 it sits at I2C address 0x41 and measures the battery path
 * through a 5 mOhm shunt (M5Stack firmware: calibrate(0.005, 8.192)).
 *
 * Datasheet: https://www.ti.com/lit/ds/symlink/ina226.pdf
 *
 * Where it fits: main/board.c reads voltage and current for the battery level
 * in the status bar (board_battery). See the table in docs/how-it-works.md.
 *
 * Some words for newcomers:
 *   - I2C is a slow two-wire bus that several chips share; each answers to its
 *     own 7-bit address. ESP-IDF's i2c_master driver does the signalling.
 *   - A register is a numbered value inside the chip (here 16 bits each).
 *     Writing and reading registers is all there is to talking to it.
 *   - Every function returns an esp_err_t, ESP-IDF's error code: ESP_OK (0)
 *     when it worked, otherwise a code that esp_err_to_name() turns into text.
 *     Measurements come back through pointer arguments.
 *   - "LSB" below is the value of one step of a register (its lowest bit).
 */
#pragma once

#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers */
#define INA226_REG_CONFIG      0x00
#define INA226_REG_SHUNT_V     0x01 /* signed, LSB 2.5 uV */
#define INA226_REG_BUS_V       0x02 /* unsigned, LSB 1.25 mV */
#define INA226_REG_POWER       0x03 /* unsigned, LSB 25 x current LSB */
#define INA226_REG_CURRENT     0x04 /* signed, LSB = current_lsb */
#define INA226_REG_CALIBRATION 0x05
#define INA226_REG_MASK_ENABLE 0x06
#define INA226_REG_ALERT_LIMIT 0x07
#define INA226_REG_MANUFACTURER_ID 0xFE /* reads 0x5449 ("TI") */
#define INA226_REG_DIE_ID          0xFF /* reads 0x2260 */

/* Number of samples averaged per result (CONFIG bits 11..9) */
typedef enum {
    INA226_AVG_1 = 0, INA226_AVG_4, INA226_AVG_16, INA226_AVG_64,
    INA226_AVG_128, INA226_AVG_256, INA226_AVG_512, INA226_AVG_1024,
} ina226_avg_t;

/* ADC conversion time per sample (CONFIG bits 8..6 for bus, 5..3 for shunt) */
typedef enum {
    INA226_CT_140US = 0, INA226_CT_204US, INA226_CT_332US, INA226_CT_588US,
    INA226_CT_1100US, INA226_CT_2116US, INA226_CT_4156US, INA226_CT_8244US,
} ina226_conv_time_t;

/* Operating mode (CONFIG bits 2..0) */
typedef enum {
    INA226_MODE_POWER_DOWN = 0,
    INA226_MODE_SHUNT_TRIG = 1,
    INA226_MODE_BUS_TRIG = 2,
    INA226_MODE_SHUNT_BUS_TRIG = 3,
    INA226_MODE_SHUNT_CONT = 5,
    INA226_MODE_BUS_CONT = 6,
    INA226_MODE_SHUNT_BUS_CONT = 7, /* the usual choice */
} ina226_mode_t;

/* Everything ina226_new() sets up. More averaging and longer conversion times
 * give steadier numbers but fewer of them per second. */
typedef struct {
    ina226_avg_t averaging;
    ina226_conv_time_t bus_conv_time;
    ina226_conv_time_t shunt_conv_time;
    ina226_mode_t mode;
    float shunt_ohms;    /* e.g. 0.005 on the Tab5 */
    float max_current_a; /* largest current you expect; sets the resolution */
} ina226_config_t;

/* The settings M5Stack's firmware uses on the Tab5 */
#define INA226_TAB5_CONFIG() {                 \
    .averaging = INA226_AVG_16,                \
    .bus_conv_time = INA226_CT_1100US,         \
    .shunt_conv_time = INA226_CT_1100US,       \
    .mode = INA226_MODE_SHUNT_BUS_CONT,        \
    .shunt_ohms = 0.005f,                      \
    .max_current_a = 8.192f,                   \
}

#define INA226_TAB5_ADDRESS 0x41

/* A pointer to what the driver keeps per chip (defined in ina226.c only). The
 * caller keeps it and passes it back, but never looks inside. */
typedef struct ina226_dev_t *ina226_handle_t;

/**
 * Attach to the bus, check the chip IDs, write configuration + calibration.
 * ESP_ERR_NOT_FOUND: something answers at that address, but it is not an
 * INA226. On any error nothing is kept and *out is left alone.
 */
esp_err_t ina226_new(i2c_master_bus_handle_t bus, uint8_t address,
                     const ina226_config_t *cfg, ina226_handle_t *out);
/** Detach from the bus and free the handle. */
esp_err_t ina226_del(ina226_handle_t ina);

/** Change averaging / conversion times / mode at run time. */
esp_err_t ina226_configure(ina226_handle_t ina, ina226_avg_t avg, ina226_conv_time_t bus_ct,
                           ina226_conv_time_t shunt_ct, ina226_mode_t mode);

/**
 * Compute and write the calibration register; the value written goes to
 * *cal_out (may be NULL). ESP_ERR_INVALID_ARG if the shunt and current don't
 * give a value the register can hold.
 */
esp_err_t ina226_calibrate(ina226_handle_t ina, float shunt_ohms, float max_current_a,
                           uint16_t *cal_out);

/* The latest measurements, already converted to volts, amps and watts. The
 * chip measures on its own all the time (in the continuous modes), so a read
 * returns at once. Current is negative when it flows the other way: on the
 * Tab5, while the battery charges. */
esp_err_t ina226_read_bus_voltage(ina226_handle_t ina, float *volts);
esp_err_t ina226_read_shunt_voltage(ina226_handle_t ina, float *volts);
esp_err_t ina226_read_current(ina226_handle_t ina, float *amps);  /* signed */
esp_err_t ina226_read_power(ina226_handle_t ina, float *watts);   /* always >= 0 */

/** Resolution of one current-register step, in A (set by ina226_calibrate). */
float ina226_current_lsb(ina226_handle_t ina);

/** Raw 16-bit register access (big-endian on the wire: high byte first). */
esp_err_t ina226_read_reg(ina226_handle_t ina, uint8_t reg, uint16_t *val);
esp_err_t ina226_write_reg(ina226_handle_t ina, uint8_t reg, uint16_t val);

#ifdef __cplusplus
}
#endif
