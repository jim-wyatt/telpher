/*
 * RX8130CE real-time clock driver (Epson), for ESP-IDF's i2c_master API.
 *
 * The RX8130CE is a tiny, very low power clock/calendar chip with a 32.768 kHz
 * crystal inside. It keeps counting while the main power is off, as long as
 * its backup supply (a small rechargeable cell or super-capacitor on VBAT)
 * holds up. On the Tab5 it sits on the internal I2C bus at address 0x32.
 *
 * Conventions used by this driver:
 *   - The RTC always stores UTC. Time zones are applied later, by the C
 *     library (setenv("TZ", ...) + tzset() + localtime_r()).
 *   - Times are exchanged as a standard `struct tm` (tm_year = years since
 *     1900, tm_mon = 0..11). The chip itself only stores years 2000..2099.
 *
 * Datasheet / application manual:
 *   https://download.epsondevice.com/td/pdf/app/RX8130CE_en.pdf
 *
 * Where it fits: main/board.c sets the system clock from this chip at start
 * (clock_init) and writes the time back once it came from the network
 * (board_clock_from_network, called by main/net.c). See "Time" in
 * docs/how-it-works.md for which network times are taken at all.
 *
 * Some words for newcomers:
 *   - I2C is a slow two-wire bus (a clock line and a data line) that several
 *     chips share; each answers to its own 7-bit address. ESP-IDF's
 *     i2c_master driver does the signalling, we only send and receive bytes.
 *   - A register is a numbered byte inside the chip. Reading or writing it is
 *     how you talk to the chip: the datasheet says what each bit means.
 *   - Every function returns an esp_err_t, ESP-IDF's error code: ESP_OK (0)
 *     when it worked, otherwise a code that esp_err_to_name() turns into text.
 *     Results come back through pointer arguments.
 *   - A handle (rx8130_handle_t) is a pointer to the driver's own data. The
 *     caller keeps it and passes it back, but never looks inside.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RX8130_I2C_ADDRESS 0x32 /* fixed 7-bit address */

/* Register map (only the ones this driver uses are listed) */
#define RX8130_REG_SEC   0x10 /* 0x10..0x16: sec, min, hour, weekday, day, month, year (BCD) */
#define RX8130_REG_EXT   0x1C /* extension: timer/FOUT settings */
#define RX8130_REG_FLAG  0x1D /* status flags */
#define RX8130_REG_CTRL0 0x1E /* control 0: STOP, interrupt enables */
#define RX8130_REG_CTRL1 0x1F /* control 1: backup battery switch + charging */

/* Flag register (0x1D) bits */
#define RX8130_FLAG_VBFF (1 << 0) /* backup supply was fully charged */
#define RX8130_FLAG_VLF  (1 << 1) /* Voltage Low Flag: oscillator stopped -> time is garbage */
#define RX8130_FLAG_RSF  (1 << 2) /* a reset was detected */
#define RX8130_FLAG_AF   (1 << 3) /* alarm fired */
#define RX8130_FLAG_TF   (1 << 4) /* countdown timer fired */
#define RX8130_FLAG_UF   (1 << 5) /* once-per-second/minute update event */
#define RX8130_FLAG_VBLF (1 << 7) /* backup supply voltage is low */

/* Control 0 register (0x1E) bits */
#define RX8130_CTRL0_AIE  (1 << 3) /* alarm interrupt enable */
#define RX8130_CTRL0_TIE  (1 << 4) /* timer interrupt enable */
#define RX8130_CTRL0_UIE  (1 << 5) /* update interrupt enable */
#define RX8130_CTRL0_STOP (1 << 6) /* stops the clock while we write it */

/* Control 1 register (0x1F) bits */
#define RX8130_CTRL1_INIEN (1 << 4) /* enable automatic VDD -> VBAT switch-over */
#define RX8130_CTRL1_CHGEN (1 << 5) /* charge the backup cell from VDD */

/* What the driver keeps per chip; defined in rx8130.c only. */
typedef struct rx8130_dev_t *rx8130_handle_t;

/**
 * Attach the RTC to an existing I2C master bus (e.g. bsp_i2c_get_handle()).
 * Probes the chip first, so a missing RTC gives a clean error instead of a crash.
 */
esp_err_t rx8130_new(i2c_master_bus_handle_t bus, uint8_t address, rx8130_handle_t *out);

/** Detach from the bus and free the handle. */
esp_err_t rx8130_del(rx8130_handle_t rtc);

/**
 * Enable the backup supply: automatic switch-over to VBAT when VDD drops
 * (INIEN) and trickle charging of the backup cell (CHGEN). This is what
 * M5Stack's firmware does at every boot (rx8130.initBat()).
 */
esp_err_t rx8130_enable_backup(rx8130_handle_t rtc);

/** Read the raw flag register (RX8130_FLAG_* bits). */
esp_err_t rx8130_get_flags(rx8130_handle_t rtc, uint8_t *flags);

/**
 * Is the stored time trustworthy? False when the voltage-low flag (VLF) is set
 * (the oscillator stopped at some point) or the registers hold impossible
 * values such as day 34 or month 13. The answer is in *valid; the result is
 * only an error if the chip could not be read at all.
 */
esp_err_t rx8130_time_is_valid(rx8130_handle_t rtc, bool *valid);

/**
 * Read the time (UTC). Returns ESP_ERR_INVALID_RESPONSE if the registers hold
 * impossible values; `utc` is still filled in so you can print them.
 */
esp_err_t rx8130_get_time(rx8130_handle_t rtc, struct tm *utc);

/**
 * Write the time (UTC, year 2000..2099). Stops the clock while writing,
 * restarts it, and clears the VLF flag so the time counts as valid again.
 */
esp_err_t rx8130_set_time(rx8130_handle_t rtc, const struct tm *utc);

/** Disable the alarm/timer/update interrupts and clear their flags. */
esp_err_t rx8130_disable_interrupts(rx8130_handle_t rtc);

/**
 * RTC -> ESP-IDF system clock (settimeofday). The system clock is the one
 * time() and gettimeofday() read; it starts at 1970 after every reset and
 * only knows the time once something sets it. Fails, and leaves the system
 * clock alone, if the chip holds impossible values.
 */
esp_err_t rx8130_sync_system_from_rtc(rx8130_handle_t rtc);

/** ESP-IDF system clock (time()) -> RTC, e.g. after an SNTP sync. */
esp_err_t rx8130_sync_rtc_from_system(rx8130_handle_t rtc);

/**
 * Low-level register access, handy for experiments and register dumps.
 * Reads or writes `len` registers from `reg` on (the chip moves on to the next
 * register by itself). Writes take at most 16 bytes: ESP_ERR_INVALID_ARG
 * otherwise.
 */
esp_err_t rx8130_read_regs(rx8130_handle_t rtc, uint8_t reg, uint8_t *buf, size_t len);
esp_err_t rx8130_write_regs(rx8130_handle_t rtc, uint8_t reg, const uint8_t *buf, size_t len);

/** Convert a UTC `struct tm` to seconds since 1970 (like timegm(), which not every libc has). */
time_t rx8130_tm_to_epoch_utc(const struct tm *utc);

#ifdef __cplusplus
}
#endif
