# Header only: a workaround for the Wi-Fi chip's factory firmware.
# A component is a folder ESP-IDF builds as one library; this one has no C
# files, only include/, which main/ (PRIV_REQUIRES c6_sdio_fix) can then use.
# The explanation is in include/c6_sdio_fix.h.
idf_component_register(INCLUDE_DIRS include)
