// Stand-in for lwIP's lwip/inet.h on the PC tests (see test/stubs/stubs.h):
// from a socket's address to lwIP's.
#pragma once

#include <netinet/in.h>

#include "lwip/ip_addr.h"

#define inet_addr_to_ip4addr(target_ipaddr, source_inaddr) \
    ip4_addr_set_u32(target_ipaddr, (source_inaddr)->s_addr)
