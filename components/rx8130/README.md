# rx8130 — Epson RX8130CE real-time clock driver

Small, commented C driver for the RX8130CE RTC on the Tab5's internal I2C bus
(address **0x32**), written for ESP-IDF's `driver/i2c_master.h` API.

```c
#include "rx8130.h"

rx8130_handle_t rtc;
ESP_ERROR_CHECK(rx8130_new(bsp_i2c_get_handle(), RX8130_I2C_ADDRESS, &rtc));
rx8130_enable_backup(rtc);              // VBAT switch-over + backup charging
bool ok;
rx8130_time_is_valid(rtc, &ok);         // false after the backup supply ran out
if (!ok) { /* rx8130_set_time(rtc, &utc_tm); */ }
rx8130_sync_system_from_rtc(rtc);       // RTC -> settimeofday()
```

| Function | What it does |
|---|---|
| `rx8130_new` / `rx8130_del` | probe the chip, attach it to a bus handle you pass in |
| `rx8130_enable_backup` | sets INIEN + CHGEN in reg 0x1F, like M5Stack's `rx8130.initBat()` |
| `rx8130_get_flags` | raw flag register 0x1D (`RX8130_FLAG_VLF`, `..._VBLF`, ...) |
| `rx8130_time_is_valid` | VLF clear **and** registers hold a real date |
| `rx8130_get_time` / `rx8130_set_time` | UTC `struct tm` ⇄ BCD registers 0x10..0x16 |
| `rx8130_disable_interrupts` | turn off alarm/timer/update IRQs and clear their flags |
| `rx8130_sync_system_from_rtc` / `rx8130_sync_rtc_from_system` | system clock helpers |
| `rx8130_read_regs` / `rx8130_write_regs` | raw access for experiments |
| `rx8130_tm_to_epoch_utc` | `timegm()` replacement that ignores `TZ` |

Conventions: the RTC stores **UTC**, years 2000–2099, month 1–12 and a
one-hot weekday (bit 0 = Sunday), exactly as the datasheet specifies.

> Heads-up: M5Stack's stock firmware writes `tm_mon` (0–11) straight into the
> month register and the weekday as a number, so a time it sets reads one
> month early here (and vice versa).

Datasheet: <https://download.epsondevice.com/td/pdf/app/RX8130CE_en.pdf>
