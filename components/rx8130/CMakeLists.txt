# RX8130CE real-time clock driver (Epson) for the Tab5's internal I2C bus.
idf_component_register(
    SRCS "rx8130.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
)
