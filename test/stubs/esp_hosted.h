// Stand-in for ESP-Hosted's esp_hosted.h on the PC tests (see test/stubs/stubs.h).
// The link to the ESP32-C6: the test fakes both. 0: it worked.
#pragma once

int esp_hosted_init(void);
int esp_hosted_connect_to_slave(void);
