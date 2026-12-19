/*
 * The WireGuard tunnel (vpn.c): what the rest of the app may ask of it.
 *
 * main.c starts it, shell.c sets it up (`vpn`), ssh.c and update.c ask whether
 * a host is reached through it. See "WireGuard" in docs/how-it-works.md.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

// not set up / our key needs the passphrase / no handshake / connected / broken
typedef enum { VPN_NONE, VPN_LOCKED, VPN_WAITING, VPN_UP, VPN_FAILED } vpn_state_t;

void vpn_start(void);                       // task: connects whenever Wi-Fi is up
vpn_state_t vpn_state(void);
bool vpn_wait_up(unsigned timeout_ms);      // false: not up within the time
bool vpn_covers(const char *host);          // is this address reached through the tunnel?
bool vpn_public_key(char *out, size_t cap); // makes this board's key the first time; false while locked
// Saves the tunnel's settings and restarts it: our address in the tunnel
// ("192.0.2.5"), the hub's public key (base64), where the hub is ("host:port")
// and the network behind it ("192.0.2.0/24"), which must hold our address.
// False: something is not valid, nothing was changed; or saving failed.
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network);
void vpn_restart(void);                     // use changed settings
