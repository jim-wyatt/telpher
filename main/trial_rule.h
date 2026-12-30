/*
 * What one attempt of the trial of a new version (update.c) proves. Plain C,
 * tested on the PC (test/update.sh).
 *
 * Until the server's key has been checked, anyone on the network can make an
 * SSH connection fail: close it, or spoil the key exchange. That must not
 * send a new version back, or whoever shares a Wi-Fi with the Tab5 could keep
 * it on an old one. So only what the right server itself says counts against
 * this version: it refuses the signature of the key it would take, or what it
 * sent is not the signed manifest. A connection that breaks off, also later,
 * could still be the network's doing.
 *
 * One more case counts: the right server has the old `manifest`, properly
 * signed, but no `manifest2`. This version could never update from there, the
 * one before can (docs/design-update-pq.md).
 *
 * update.c runs the trial and calls trial_attempt() after each try; app.h has
 * ssh_result_t. docs/how-it-works.md lists it under updates.
 */
#pragma once

#include <stdbool.h>

#include "app.h"

typedef enum {
    WORKS,    // fetched the genuine manifest2
    BROKEN,   // the right server says this version can't update from it: see above
    UNSURE,   // the network or the server may be to blame: try again later
    NO_PROOF, // it would ask, doesn't know our key, or has no files: no conclusion
} attempt_t;

// What one try to fetch manifest2 proves about this version.
// r: what ssh_fetch() said; genuine: both its signatures are right.
static inline attempt_t trial_attempt(ssh_result_t r, bool genuine)
{
    switch (r) {
    case SSH_ENDED: return genuine ? WORKS : BROKEN;
    case SSH_SIGNATURE_REFUSED: return BROKEN;
    case SSH_LOST:
    case SSH_UNREACHABLE: return UNSURE;
    default: return NO_PROOF; // refused: it would ask, or doesn't know us. failed: no files there
    }
}

// The server had no manifest2, so the try asked for the old manifest. r: what
// ssh_fetch() said then; genuine: its Ed25519 signature is right. If it is,
// only manifest2 is missing there. Anything else that came proves nothing.
static inline attempt_t trial_old_manifest(ssh_result_t r, bool genuine)
{
    if (r == SSH_ENDED) return genuine ? BROKEN : NO_PROOF;
    return trial_attempt(r, false);
}
