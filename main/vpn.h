/*
 * The WireGuard tunnel (vpn.c): what the rest of the app may ask of it.
 *
 * main.c starts it, shell.c sets it up (`vpn`), ssh.c and update.c ask whether
 * a host is reached through it. See "WireGuard" in docs/how-it-works.md.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#include "vault.h"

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
// False: something is not valid (see vpn_valid()), nothing was changed; or saving failed.
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network);
// Saves the preshared key (32 bytes in base64, as `wg genpsk` prints it) and
// restarts the tunnel; NULL removes it. False: not such a key, nothing was
// changed; or the keys are locked, or saving failed.
bool vpn_set_psk(const char *psk);
// Is there one? SECRET_BAD: damaged, and the tunnel waits for a new one.
secret_t vpn_psk(void);
// The first version that knows a preshared key (versions are UTC times, see
// CMakeLists.txt). An older one, after `update back`, starts the tunnel without
// it, and the hub refuses that.
#define VPN_PSK_SINCE "20261219.154216"
// Would vpn_set() take these? It only looks: nothing is saved.
bool vpn_valid(const char *address, const char *peer, const char *endpoint, const char *network);
void vpn_restart(void);                     // use changed settings
