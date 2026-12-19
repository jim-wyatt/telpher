// Stand-in for lwIP's lwip/ip_addr.h on the PC tests (see test/stubs/stubs.h),
// as the Tab5 builds lwIP: IPv4 only (CONFIG_LWIP_IPV6 is off), so an ip_addr_t
// is an IPv4 address and setting its type does nothing.
#pragma once

#include <stdint.h>

typedef struct {
    uint32_t addr; // in network order
} ip4_addr_t;
typedef ip4_addr_t ip_addr_t;

#define IPADDR_TYPE_V4   0U
#define ip_2_ip4(ipaddr) (ipaddr)
#define IP_SET_TYPE_VAL(ipaddr, iptype)
#define ip4_addr_set_u32(dest, src) ((dest)->addr = (src))
