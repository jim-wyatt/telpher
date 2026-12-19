// Stand-in for the sdkconfig.h an ESP-IDF build writes from the project's
// settings (see test/stubs/stubs.h). Only what a file tested on the PC uses;
// the values are the defaults of main/Kconfig.projbuild.
#pragma once

#define CONFIG_TELPHER_TZ "UTC0"
