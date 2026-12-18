# INA226 current/voltage/power monitor driver (TI) for the Tab5's internal I2C bus.
idf_component_register(
    SRCS "ina226.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
)
