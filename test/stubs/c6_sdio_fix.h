// Stand-in for components/c6_sdio_fix on the PC tests (see test/stubs/stubs.h).
// The real one is a static inline function that writes to the C6 over SDIO;
// here it is the test's fake, which can note that it was called.
#pragma once

void c6_sdio_fix_apply(void);
