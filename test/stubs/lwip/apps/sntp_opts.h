// Stand-in for lwIP's apps/sntp_opts.h on the PC tests (see test/stubs/stubs.h).
// What main/CMakeLists.txt sets for the app's build, which net.c checks for:
// the SNTP client takes only an answer to its own question.
#pragma once

#define SNTP_CHECK_RESPONSE 2
#define SNTP_COMP_ROUNDTRIP 1
