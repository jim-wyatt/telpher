# INA226 current/voltage/power monitor driver (TI) for the Tab5's internal I2C bus.
# A component: ESP-IDF builds it as a library. INCLUDE_DIRS is what other
# components may include; REQUIRES names the components its header needs.
idf_component_register(
    SRCS "ina226.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
)
