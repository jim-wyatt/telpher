#pragma once
#include <stdbool.h>
#include <stddef.h>

// not set up / our key needs the passphrase / no handshake / connected / broken
typedef enum { VPN_NONE, VPN_LOCKED, VPN_WAITING, VPN_UP, VPN_FAILED } vpn_state_t;

void vpn_start(void);                       // task: connects whenever Wi-Fi is up
vpn_state_t vpn_state(void);
bool vpn_wait_up(unsigned timeout_ms);
bool vpn_covers(const char *host);          // is this address reached through the tunnel?
bool vpn_public_key(char *out, size_t cap); // makes this board's key the first time; false while locked
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network);
void vpn_restart(void);                     // use changed settings
