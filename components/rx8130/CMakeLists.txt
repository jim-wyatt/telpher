# RX8130CE real-time clock driver (Epson) for the Tab5's internal I2C bus.
# A component: ESP-IDF builds it as a library. INCLUDE_DIRS is what other
# components may include; REQUIRES names the components its header needs.
idf_component_register(
    SRCS "rx8130.c" "rx8130_decode.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
)
