// Stand-in for ESP-IDF's esp_bit_defs.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#define BIT0 0x00000001
#define BIT1 0x00000002
#define BIT2 0x00000004
#define BIT3 0x00000008
#define BIT(nr) (1UL << (nr))
