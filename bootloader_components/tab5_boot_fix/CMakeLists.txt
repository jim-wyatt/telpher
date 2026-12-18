idf_component_register(SRCS "tab5_boot_fix.c"
                       PRIV_REQUIRES esp_hal_timg)

# The bootloader only calls hooks that are linked in; force this object in.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u bootloader_hooks_include")
