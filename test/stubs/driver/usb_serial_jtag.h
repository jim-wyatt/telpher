// Stand-in for ESP-IDF's driver/usb_serial_jtag.h on the PC tests (see
// test/stubs/stubs.h): the bytes a computer types over the USB cable. The test
// fakes the functions.
#pragma once

#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint32_t tx_buffer_size, rx_buffer_size;
} usb_serial_jtag_driver_config_t;

esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *config);
// Up to length bytes into buf, waiting up to ticks for the first; 0: none came.
int usb_serial_jtag_read_bytes(void *buf, uint32_t length, uint32_t ticks);
