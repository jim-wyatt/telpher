#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef enum { VPN_NONE, VPN_WAITING, VPN_UP, VPN_FAILED } vpn_state_t; // not set up / no handshake / connected / broken

void vpn_start(void);                       // task: connects whenever Wi-Fi is up
vpn_state_t vpn_state(void);
bool vpn_wait_up(unsigned timeout_ms);
bool vpn_covers(const char *host);          // is this address reached through the tunnel?
bool vpn_public_key(char *out, size_t cap); // makes this board's key the first time
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network);
void vpn_restart(void);                     // use changed settings
