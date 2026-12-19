# The top of the build. `idf.py build` reads this file first; ESP-IDF's
# project.cmake then finds the components: main/ (our app), components/ (our
# drivers and libvterm), managed_components/ (downloaded, listed in
# main/idf_component.yml) and ESP-IDF's own. A component is a folder with its
# own CMakeLists.txt that builds one library; see main/CMakeLists.txt.
# Settings chosen in `idf.py menuconfig` end up in sdkconfig (the defaults for
# this board are in sdkconfig.defaults) and reach the C code as CONFIG_...
# macros. docs/how-it-works.md has the overview.
cmake_minimum_required(VERSION 3.22)
# Only compile "main" and what it needs, not every component of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The WireGuard library has room for one address range per peer by default, and
# uses it for our own address: nothing else could be sent into the tunnel.
# This is set for every component, because the library reads it in its own
# files (see "WireGuard" in docs/how-it-works.md).
idf_build_set_property(COMPILE_DEFINITIONS "CONFIG_WIREGUARD_MAX_SRC_IPS=4" APPEND)
# The version is when it was built: tools/publish.py passes the one it signs,
# otherwise it is when the build was last configured. update.c only installs
# a newer version, and clock_rule.c takes no network time earlier than it.
set(PROJECT_VER "$ENV{TELPHER_VERSION}")
if(PROJECT_VER STREQUAL "")
    string(TIMESTAMP PROJECT_VER "%Y%m%d.%H%M%S" UTC)
endif()
project(telpher)
