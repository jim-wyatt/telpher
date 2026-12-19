/*
 * Keeps Wi-Fi alive when a lot of data arrives at once.
 *
 * Background: the ESP32-P4, which runs this app, has no radio. Wi-Fi is done
 * by a second chip on the Tab5, an ESP32-C6, with its own firmware. The two
 * talk over SDIO (the bus that SD cards use), and Espressif's ESP-Hosted
 * library makes the C6 look like a local Wi-Fi chip to ESP-IDF. main/net.c
 * starts it; see "Hardware" in docs/how-it-works.md. CLAUDE.md says why the
 * C6's firmware is never updated from here.
 *
 * The ESP32-C6 bundles up to 20 packets into one SDIO transfer to the
 * ESP32-P4. ESP-Hosted 3.1.0 asks the C6 how big such a bundle can get, but the
 * Tab5's factory C6 firmware (v1.4.1) is too old to answer, and the driver then
 * makes room for a single packet. The first bundle doesn't fit:
 *
 *     E eh_sdio: SDIO RX read (2560 bytes) exceeds staging target (1536 bytes)
 *
 * It is never read, nothing after it arrives either, and Wi-Fi is dead until
 * the next restart. Telling the driver the real size prevents that. It costs
 * 2 x 30 KB of internal RAM.
 *
 * Call it once, right after esp_hosted_connect_to_slave(). The function it
 * uses is not in a public ESP-Hosted header: check whether this is still
 * needed when updating esp_hosted, or if the C6 ever gets newer firmware.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void eh_host_bus_sdio_set_rx_staging_target(uint32_t target_size); // in esp_hosted

// Room for the largest bundle: 20 packets of 1536 bytes each. "static inline"
// in a header: there is no .c file, every file that includes this gets it.
static inline void c6_sdio_fix_apply(void)
{
    eh_host_bus_sdio_set_rx_staging_target(20 * 1536);
}

#ifdef __cplusplus
}
#endif
