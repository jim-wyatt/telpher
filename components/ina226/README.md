# ina226 — TI INA226 power monitor driver

Small, commented C driver for the INA226 current/voltage/power monitor, written
for ESP-IDF's `driver/i2c_master.h` API. On the Tab5 it sits at **0x41** on the
internal I2C bus and measures the battery path through a **5 mΩ** shunt
(M5Stack firmware: `calibrate(0.005, 8.192)`).

```c
#include "ina226.h"

ina226_handle_t ina;
const ina226_config_t cfg = INA226_TAB5_CONFIG(); // 16x avg, 1.1 ms, 5 mOhm, 8.192 A
ESP_ERROR_CHECK(ina226_new(bsp_i2c_get_handle(), INA226_TAB5_ADDRESS, &cfg, &ina));

float v, a, w;
ina226_read_bus_voltage(ina, &v);   // V on the VBUS pin (1.25 mV/bit)
ina226_read_current(ina, &a);       // signed, current_lsb per bit
ina226_read_power(ina, &w);         // 25 x current_lsb per bit
```

| Function | What it does |
|---|---|
| `ina226_new` / `ina226_del` | probe, check IDs (0x5449 / 0x2260), configure + calibrate |
| `ina226_configure` | averaging, bus/shunt conversion time, mode |
| `ina226_calibrate` | `current_lsb = Imax / 32768`, `CAL = 0.00512 / (current_lsb × R)` |
| `ina226_read_bus_voltage` / `_shunt_voltage` / `_current` / `_power` | measurements |
| `ina226_read_reg` / `ina226_write_reg` | raw 16-bit register access |

With the Tab5 settings: current_lsb = 0.25 mA, CAL = 4096, max ±8.19 A
(the shunt's ±81.92 mV range would allow ±16 A).

Datasheet: <https://www.ti.com/lit/ds/symlink/ina226.pdf>
