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
# The version is a UTC time, "YYYYMMDD.HHMMSS". update.c only installs a newer
# version, and clock_rule.c takes no network time earlier than it.
# tools/publish.py passes the one it signs. Otherwise it is the time of the last
# commit, so that the same commit always gives the same image, whoever builds it
# and when (docs/releasing.md): SOURCE_DATE_EPOCH if it is set, which
# string(TIMESTAMP) uses by itself, or else git's. The commit is older than the
# build, so the clock rule stays safe. Outside its own git checkout, or when git
# refuses the folder, it is the time the build was configured, as before.
set(PROJECT_VER "$ENV{TELPHER_VERSION}")
if(PROJECT_VER STREQUAL "")
    if("$ENV{SOURCE_DATE_EPOCH}" STREQUAL "")
        # Only from this project's own repository: a copy of the source unpacked
        # inside some other repository must not take that one's time.
        set(commit_time "")
        execute_process(
            COMMAND git rev-parse --show-toplevel
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            OUTPUT_VARIABLE git_top
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        file(REAL_PATH "${CMAKE_SOURCE_DIR}" here)
        if(IS_DIRECTORY "${git_top}")
            file(REAL_PATH "${git_top}" git_top)
        endif()
        if(git_top STREQUAL here)
            execute_process(
                COMMAND git log -1 --format=%ct
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE commit_time
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
        endif()
        if(commit_time MATCHES "^[0-9]+$")
            set(ENV{SOURCE_DATE_EPOCH} ${commit_time})
            # git notes every new commit and checkout in this file: configure
            # again then, or a plain build would keep the old version.
            execute_process(
                COMMAND git rev-parse --path-format=absolute --git-path logs/HEAD
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE head_log
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
            if(EXISTS "${head_log}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${head_log}")
            endif()
        else()
            message(WARNING "No commit time from git: the version is the time of this build, "
                            "so the image can't be built the same again")
        endif()
    endif()
    string(TIMESTAMP PROJECT_VER "%Y%m%d.%H%M%S" UTC)
endif()
project(telpher)
