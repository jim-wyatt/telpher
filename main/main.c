/*
 * Telpher: a console and SSH client for the Tab5 + keyboard. Start here.
 *
 *   Tab5 Keyboard --> keyboard.c/keymap.c --> key queue
 *                                               |
 *                     shell.c (commands)  <-----+-----> ssh.c (libssh) <--> server
 *                               \                        /
 *                                +--> term.c (libvterm) <+
 *                                         |
 *                                      screen.c/render.c --> frame buffer
 *
 * See app.h for what each file offers, and docs/how-it-works.md for the
 * picture as a whole.
 *
 * There is no main(): at power-on the bootloader (a small program at the start
 * of the flash) picks a copy of this app and loads it, ESP-IDF's start-up code
 * sets up the chip and starts FreeRTOS (the small operating system that comes
 * with ESP-IDF), and then it calls app_main() below in a task of its own. app_main()
 * only starts things: each part then runs in its own FreeRTOS task (a thread
 * with its own stack), and returning from app_main() ends only that first
 * task, not the program.
 */
#include "app.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "update.h"
#include "vpn.h"

// A task of its own, not an esp_timer: writing the log can block, and the Wi-Fi
// needs the timer task. It ends after this, so its stack is lent for a minute only.
static void log_stacks_later(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(60000));
    board_log_stacks("60 s after start");
    vTaskDelete(NULL);
}

// The order matters: see the comment on each line.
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
    // The arguments: function, name, stack size in bytes, argument, priority
    // (higher runs first when both are ready), no handle wanted, and core 0 of
    // the two (the drawing task in screen.c has core 1).
    if (xTaskCreatePinnedToCore(shell_task, "shell", 80 * 1024, NULL, 5, NULL, 0) != pdPASS) {
        ESP_LOGE("main", "Not enough memory for the console");
        if (update_on_trial()) esp_restart();
    }
    // Once Wi-Fi and the first session are likely up, and again after each SSH session.
    xTaskCreate(log_stacks_later, "stacks", 3072, NULL, 1, NULL);
}
