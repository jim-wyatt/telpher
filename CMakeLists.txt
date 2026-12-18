cmake_minimum_required(VERSION 3.22)
# Only compile "main" and what it needs, not every component of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The WireGuard library has room for one address range per peer by default, and
# uses it for our own address: nothing else could be sent into the tunnel.
idf_build_set_property(COMPILE_DEFINITIONS "CONFIG_WIREGUARD_MAX_SRC_IPS=4" APPEND)
# The version is when it was built: tools/publish.py passes the one it signs,
# otherwise it is when the build was last configured.
set(PROJECT_VER "$ENV{CYBERDECK_VERSION}")
if(PROJECT_VER STREQUAL "")
    string(TIMESTAMP PROJECT_VER "%Y%m%d.%H%M%S" UTC)
endif()
project(cyberdeck)
