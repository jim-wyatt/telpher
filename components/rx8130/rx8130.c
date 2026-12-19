/*
 * RX8130CE real-time clock driver - see include/rx8130.h for the overview.
 *
 * Used by main/board.c only. The ESP_RETURN_ON_ERROR / ESP_RETURN_ON_FALSE
 * macros (esp_check.h) log a message and return the error code at once if a
 * step fails, so each function stops at the first problem.
 */
#include "rx8130.h"

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "rx8130";

// A transfer that takes longer than this has failed (the chip answers in well
// under a millisecond). 400 kHz is the fastest the chip allows.
#define I2C_TIMEOUT_MS 50
#define I2C_SPEED_HZ   400000

// Behind rx8130_handle_t: ESP-IDF's handle for this chip on the shared bus.
struct rx8130_dev_t {
    i2c_master_dev_handle_t dev;
};

/* ---------------------------------------------------------------------------
 * BCD helpers: the chip stores each decimal digit in its own nibble,
 * so 45 seconds is stored as 0x45 (not 0x2D).
 * ------------------------------------------------------------------------- */
static uint8_t bcd_to_bin(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t bin_to_bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

/* ---------------------------------------------------------------------------
 * Register access. The RX8130 uses the classic "write register address,
 * then read/write N bytes" pattern and auto-increments the address.
 * ------------------------------------------------------------------------- */
esp_err_t rx8130_read_regs(rx8130_handle_t rtc, uint8_t reg, uint8_t *buf, size_t len)
{
    ESP_RETURN_ON_FALSE(rtc && buf, ESP_ERR_INVALID_ARG, TAG, "bad args");
    return i2c_master_transmit_receive(rtc->dev, &reg, 1, buf, len, I2C_TIMEOUT_MS);
}

esp_err_t rx8130_write_regs(rx8130_handle_t rtc, uint8_t reg, const uint8_t *buf, size_t len)
{
    ESP_RETURN_ON_FALSE(rtc && buf && len <= 16, ESP_ERR_INVALID_ARG, TAG, "bad args");
    uint8_t tx[17];
    tx[0] = reg;
    memcpy(&tx[1], buf, len);
    return i2c_master_transmit(rtc->dev, tx, len + 1, I2C_TIMEOUT_MS);
}

static esp_err_t read_reg(rx8130_handle_t rtc, uint8_t reg, uint8_t *val)
{
    return rx8130_read_regs(rtc, reg, val, 1);
}

static esp_err_t write_reg(rx8130_handle_t rtc, uint8_t reg, uint8_t val)
{
    return rx8130_write_regs(rtc, reg, &val, 1);
}

/* Read-modify-write: set the bits in `set`, clear the bits in `clear`. */
static esp_err_t update_reg(rx8130_handle_t rtc, uint8_t reg, uint8_t set, uint8_t clear)
{
    uint8_t v;
    ESP_RETURN_ON_ERROR(read_reg(rtc, reg, &v), TAG, "read 0x%02x", reg);
    v = (uint8_t)((v & ~clear) | set);
    return write_reg(rtc, reg, v);
}

/* ---------------------------------------------------------------------------
 * Lifecycle
 * ------------------------------------------------------------------------- */
esp_err_t rx8130_new(i2c_master_bus_handle_t bus, uint8_t address, rx8130_handle_t *out)
{
    ESP_RETURN_ON_FALSE(bus && out, ESP_ERR_INVALID_ARG, TAG, "bad args");

    // Probing first means "no chip" becomes an error code, not a crash later.
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, address, I2C_TIMEOUT_MS), TAG,
                        "no RX8130 answering at 0x%02x", address);

    rx8130_handle_t rtc = calloc(1, sizeof(*rtc));
    ESP_RETURN_ON_FALSE(rtc, ESP_ERR_NO_MEM, TAG, "no memory");

    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &rtc->dev);
    if (err != ESP_OK) {
        free(rtc);
        return err;
    }
    *out = rtc;
    return ESP_OK;
}

esp_err_t rx8130_del(rx8130_handle_t rtc)
{
    ESP_RETURN_ON_FALSE(rtc, ESP_ERR_INVALID_ARG, TAG, "bad args");
    esp_err_t err = i2c_master_bus_rm_device(rtc->dev);
    free(rtc);
    return err;
}

/* ---------------------------------------------------------------------------
 * Backup supply and status
 * ------------------------------------------------------------------------- */
esp_err_t rx8130_enable_backup(rx8130_handle_t rtc)
{
    // INIEN: when VDD (the board's 3.3 V) disappears, switch to VBAT.
    // CHGEN: while VDD is present, top up the backup cell through the chip.
    // Same as M5Stack's rx8130.initBat(), which sets bits 4 and 5 of 0x1F.
    return update_reg(rtc, RX8130_REG_CTRL1, RX8130_CTRL1_INIEN | RX8130_CTRL1_CHGEN, 0);
}

esp_err_t rx8130_get_flags(rx8130_handle_t rtc, uint8_t *flags)
{
    ESP_RETURN_ON_FALSE(flags, ESP_ERR_INVALID_ARG, TAG, "bad args");
    return read_reg(rtc, RX8130_REG_FLAG, flags);
}

esp_err_t rx8130_disable_interrupts(rx8130_handle_t rtc)
{
    ESP_RETURN_ON_ERROR(update_reg(rtc, RX8130_REG_CTRL0, 0,
                                   RX8130_CTRL0_AIE | RX8130_CTRL0_TIE | RX8130_CTRL0_UIE),
                        TAG, "ctrl0");
    // Flags are cleared by writing 0 to them; leave VLF alone (only a successful
    // set_time() should declare the time valid again).
    return update_reg(rtc, RX8130_REG_FLAG, 0, RX8130_FLAG_AF | RX8130_FLAG_TF | RX8130_FLAG_UF);
}

/* ---------------------------------------------------------------------------
 * Time
 * ------------------------------------------------------------------------- */

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's
// "days_from_civil"). Lets us convert UTC without touching the TZ setting.
static int64_t days_from_civil(int y, int m /* 1..12 */, int d /* 1..31 */)
{
    y -= m <= 2;                                    // years start in March here
    const int era = (y >= 0 ? y : y - 399) / 400;   // 400-year cycles
    const int yoe = y - era * 400;                  // year of era   [0, 399]
    const int doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1; // [0, 365]
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           // [0, 146096]
    return (int64_t)era * 146097 + doe - 719468;    // 719468 = days 0000-03-01 -> 1970-01-01
}

time_t rx8130_tm_to_epoch_utc(const struct tm *t)
{
    int64_t days = days_from_civil(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday);
    return (time_t)(days * 86400 + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec);
}

static int days_in_month(int year, int month /* 1..12 */)
{
    static const uint8_t dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return (month == 2 && leap) ? 29 : dim[month - 1];
}

esp_err_t rx8130_get_time(rx8130_handle_t rtc, struct tm *utc)
{
    ESP_RETURN_ON_FALSE(utc, ESP_ERR_INVALID_ARG, TAG, "bad args");

    // One burst read of all 7 registers: the chip freezes its counters for
    // the duration of the transfer, so we never see e.g. 12:59 -> 12:00.
    uint8_t r[7];
    ESP_RETURN_ON_ERROR(rx8130_read_regs(rtc, RX8130_REG_SEC, r, sizeof(r)), TAG, "read time");

    memset(utc, 0, sizeof(*utc));
    utc->tm_sec = bcd_to_bin(r[0] & 0x7F);
    utc->tm_min = bcd_to_bin(r[1] & 0x7F);
    utc->tm_hour = bcd_to_bin(r[2] & 0x3F); // always 24-hour mode
    utc->tm_mday = bcd_to_bin(r[4] & 0x3F);
    utc->tm_mon = bcd_to_bin(r[5] & 0x1F) - 1; // chip: 1..12, struct tm: 0..11
    utc->tm_year = bcd_to_bin(r[6]) + 100;     // chip: 00..99 = 2000..2099
    // Weekday is "one-hot": bit 0 = Sunday ... bit 6 = Saturday.
    utc->tm_wday = (r[3] & 0x7F) ? __builtin_ctz(r[3] & 0x7F) : 0;

    int year = utc->tm_year + 1900, month = utc->tm_mon + 1;
    bool sane = utc->tm_sec < 60 && utc->tm_min < 60 && utc->tm_hour < 24 &&
                month >= 1 && month <= 12 && utc->tm_mday >= 1 &&
                utc->tm_mday <= days_in_month(year, month) &&
                (r[0] & 0x0F) <= 9 && (r[1] & 0x0F) <= 9 && (r[2] & 0x0F) <= 9 &&
                (r[4] & 0x0F) <= 9 && (r[5] & 0x0F) <= 9 && (r[6] & 0x0F) <= 9;
    if (!sane) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    // Recompute weekday/day-of-year from the date, so they are always right.
    time_t epoch = rx8130_tm_to_epoch_utc(utc);
    gmtime_r(&epoch, utc);
    return ESP_OK;
}

esp_err_t rx8130_time_is_valid(rx8130_handle_t rtc, bool *valid)
{
    ESP_RETURN_ON_FALSE(valid, ESP_ERR_INVALID_ARG, TAG, "bad args");
    uint8_t flags;
    ESP_RETURN_ON_ERROR(rx8130_get_flags(rtc, &flags), TAG, "flags");
    struct tm t;
    esp_err_t err = rx8130_get_time(rtc, &t);
    if (err != ESP_OK && err != ESP_ERR_INVALID_RESPONSE) {
        return err;
    }
    *valid = !(flags & RX8130_FLAG_VLF) && err == ESP_OK;
    return ESP_OK;
}

esp_err_t rx8130_set_time(rx8130_handle_t rtc, const struct tm *utc)
{
    ESP_RETURN_ON_FALSE(utc, ESP_ERR_INVALID_ARG, TAG, "bad args");
    int year = utc->tm_year + 1900;
    ESP_RETURN_ON_FALSE(year >= 2000 && year <= 2099, ESP_ERR_INVALID_ARG, TAG,
                        "RX8130 only stores years 2000..2099 (got %d)", year);

    // Normalise (fixes out-of-range fields and computes the weekday).
    time_t epoch = rx8130_tm_to_epoch_utc(utc);
    struct tm t;
    gmtime_r(&epoch, &t);

    const uint8_t r[7] = {
        bin_to_bcd((uint8_t)t.tm_sec),
        bin_to_bcd((uint8_t)t.tm_min),
        bin_to_bcd((uint8_t)t.tm_hour),
        (uint8_t)(1 << t.tm_wday),
        bin_to_bcd((uint8_t)t.tm_mday),
        bin_to_bcd((uint8_t)(t.tm_mon + 1)),
        bin_to_bcd((uint8_t)(t.tm_year - 100)),
    };

    // STOP=1 freezes the counters (and the sub-second prescaler), so the
    // new time starts counting from exactly .000 when we release it.
    ESP_RETURN_ON_ERROR(update_reg(rtc, RX8130_REG_CTRL0, RX8130_CTRL0_STOP, 0), TAG, "stop");
    esp_err_t err = rx8130_write_regs(rtc, RX8130_REG_SEC, r, sizeof(r));
    // Always try to restart the clock, even if the write failed.
    esp_err_t err2 = update_reg(rtc, RX8130_REG_CTRL0, 0, RX8130_CTRL0_STOP);
    ESP_RETURN_ON_ERROR(err, TAG, "write time");
    ESP_RETURN_ON_ERROR(err2, TAG, "start");

    // The time is good now: clear the voltage-low flag (write 0 to it).
    return update_reg(rtc, RX8130_REG_FLAG, 0, RX8130_FLAG_VLF);
}

/* ---------------------------------------------------------------------------
 * System clock helpers
 * ------------------------------------------------------------------------- */
esp_err_t rx8130_sync_system_from_rtc(rx8130_handle_t rtc)
{
    struct tm t;
    ESP_RETURN_ON_ERROR(rx8130_get_time(rtc, &t), TAG, "get time");
    struct timeval tv = {.tv_sec = rx8130_tm_to_epoch_utc(&t), .tv_usec = 0};
    return settimeofday(&tv, NULL) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t rx8130_sync_rtc_from_system(rx8130_handle_t rtc)
{
    time_t now = time(NULL);
    struct tm t;
    gmtime_r(&now, &t);
    return rx8130_set_time(rtc, &t);
}
