// Stand-in for lwIP's lwip/sockets.h on the PC tests (see test/stubs/stubs.h):
// the PC's own sockets, and lwIP's inet_ntoa_r(), which the PC lacks.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stddef.h>
#include <sys/socket.h>

static inline char *inet_ntoa_r(struct in_addr addr, char *buf, int len)
{
    return inet_ntop(AF_INET, &addr, buf, (socklen_t)len) ? buf : NULL;
}
