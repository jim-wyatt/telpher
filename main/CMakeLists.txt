idf_component_register(
    SRCS "main.c" "term.c" "render.c" "keymap.c" "clock_rule.c" "statusbar.c"        # portable core (see test/)
         "screen.c" "keyboard.c" "board.c" "net.c" "vpn.c" "wifi_ui.c" "shell.c" "ssh.c" "ping.c"
         "update.c" "manifest.c" "vault.c"
    PRIV_REQUIRES libvterm rx8130 ina226 c6_sdio_fix esphome__libsodium argon2
                  esp_driver_usb_serial_jtag esp_driver_gpio esp_driver_i2c esp_lcd esp_mm
                  esp_timer esp_wifi esp_netif esp_event nvs_flash lwip pthread app_update esp_app_format
    # Terminal fonts, made by tools/make_term_font.py
    EMBED_FILES "fonts/term10x20.bin" "fonts/term12x24.bin" "fonts/term16x32.bin"
)

# libsodium and libssh each have a function of this name, and a program can
# only have one. Nobody calls libsodium's: give it another name.
idf_component_get_property(sodium esphome__libsodium COMPONENT_LIB)
target_compile_definitions(${sodium} PRIVATE crypto_sign_ed25519_open=sodium_crypto_sign_ed25519_open)
