/*
 * Cyberdeck: a console and SSH client for the Tab5 + keyboard.
 *
 *   Tab5 Keyboard --> keyboard.c/keymap.c --> key queue
 *                                               |
 *                     shell.c (commands)  <-----+-----> ssh.c (libssh) <--> server
 *                               \                        /
 *                                +--> term.c (libvterm) <+
 *                                         |
 *                                      screen.c/render.c --> frame buffer
 *
 * See app.h for what each file offers.
 */
#include "app.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "update.h"
#include "vpn.h"

void app_main(void)
{
    board_init();                 // first: it resets the chip that also powers the Wi-Fi
    update_start();               // a new version is on trial until screen, Wi-Fi and tunnel work
    if (!screen_start()) {
        ESP_LOGE("main", "The display did not start");
        if (update_on_trial()) esp_restart(); // back to the version that could
        return;
    }
    keyboard_start();
    net_start();                  // carries on in the background
    vpn_start();                  // waits for the Wi-Fi
    // The SSH key exchange runs in this task, and the post-quantum part of it
    // (ML-KEM) alone puts some 40 KB on the stack.
    if (xTaskCreatePinnedToCore(shell_task, "shell", 80 * 1024, NULL, 5, NULL, 0) != pdPASS) {
        ESP_LOGE("main", "Not enough memory for the console");
        if (update_on_trial()) esp_restart();
    }
}
