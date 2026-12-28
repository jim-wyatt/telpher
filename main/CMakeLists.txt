# The app itself: the "main" component. idf_component_register() tells
# ESP-IDF what this component is made of:
#   SRCS           the C files to compile
#   PRIV_REQUIRES  the other components whose headers these files include
#                  (only what is listed can be included, which keeps the
#                  build small: see COMPONENTS in the top CMakeLists.txt)
#   EMBED_FILES    files built into the app as they are; the code finds each
#                  through symbols named _binary_<name>_start and _end
# The names in PRIV_REQUIRES are folders in components/ (ours), in
# managed_components/ (downloaded, see idf_component.yml; "esphome__libsodium"
# is "esphome/libsodium" there) or in ESP-IDF (esp_driver_*, esp_wifi, ...).
# The components listed in idf_component.yml (board support, libssh,
# WireGuard, the Wi-Fi link) need not be repeated here: ESP-IDF adds them.
idf_component_register(
    SRCS "main.c" "term.c" "render.c" "keymap.c" "clock_rule.c" "battery_rule.c" "statusbar.c" "gesture.c" "usbkeys.c"  # portable core (see test/)
         "screen.c" "keyboard.c" "touch.c" "board.c" "net.c" "vpn.c" "wifi_ui.c" "shell.c" "ssh.c" "ping.c"
         "update.c" "manifest.c" "vault.c" "voice.c" "talk.c"
    PRIV_REQUIRES libvterm rx8130 ina226 c6_sdio_fix esphome__libsodium argon2
                  esp_driver_usb_serial_jtag esp_driver_gpio esp_driver_i2c esp_lcd espressif__esp_lcd_touch esp_mm
                  esp_timer esp_wifi esp_netif esp_event nvs_flash lwip pthread app_update esp_app_format
    # Terminal fonts, made by tools/make_term_font.py
    EMBED_FILES "fonts/term10x20.bin" "fonts/term12x24.bin" "fonts/term16x32.bin"
)

# libsodium and libssh each have a function of this name, and a program can
# only have one. Nobody calls libsodium's: give it another name. The linker
# would otherwise stop with "multiple definition". COMPONENT_LIB is the name of
# the library CMake builds for a component, so its settings can be changed
# from here.
idf_component_get_property(sodium esphome__libsodium COMPONENT_LIB)
target_compile_definitions(${sodium} PRIVATE crypto_sign_ed25519_open=sodium_crypto_sign_ed25519_open)

# lwIP's SNTP client takes any answer that arrives at its port unless told to
# check it: then only from the server it asked, and only an answer that
# repeats the time it sent with the question (CHECK_RESPONSE 2). It also allows
# for the time the answer took (COMP_ROUNDTRIP). PUBLIC, so that net.c can make
# sure it was built that way.
idf_component_get_property(lwip lwip COMPONENT_LIB)
target_compile_definitions(${lwip} PUBLIC SNTP_CHECK_RESPONSE=2 SNTP_COMP_ROUNDTRIP=1)

# The public update key (main/update_key.h, ignored by git) is looked up here,
# not with __has_include in update.c: ccache can't see a file appear or
# vanish, so it served an app without the key after the key was made. A
# definition changes the compiler command line, which ccache does notice.
# CONFIGURE_DEPENDS makes the build check the folder each time and run CMake
# again when the file is added or removed (a plain configure dependency on a
# file that doesn't exist yet is not noticed). A changed key is an ordinary
# header change. Without the key the app builds, but can't install updates
# (CLAUDE.md says when that matters).
file(GLOB update_key CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/update_key.h)
if(update_key)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TELPHER_UPDATE_KEY=1)
endif()
