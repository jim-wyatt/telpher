/*
 * The RX8130's time registers -> struct tm. Plain C, no ESP-IDF calls, so
 * test/host_test.c checks it on the PC; rx8130.c reads the registers and
 * calls it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

// r: the 7 registers from 0x10 on (seconds, minutes, hours, weekday, day,
// month, year), each decimal digit in its own nibble. Fills utc (seconds to
// year and the weekday as the chip has them) and returns true if every digit
// and every field is in range. After a power loss, or on a bus that misread,
// the chip may hold anything: such a time must not be used.
bool rx8130_decode_time(const uint8_t r[7], struct tm *utc);
