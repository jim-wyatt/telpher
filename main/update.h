// Installing a new version of this app over the network.
//
// The code is in update.c; its header explains OTA slots, the trial and going
// back. main.c calls update_start(), shell.c the rest. See docs/updates.md.
#pragma once

#include <stdbool.h>

// Starts the trial of a new version, if this is one: it is kept once the
// console, Wi-Fi, the tunnel and the update path have worked.
void update_start(void);          // call once at startup, before screen and network
bool update_on_trial(void);       // a new version that has not proved itself yet
// The signatures it wants on an update, in words. NULL: built without keys, updates are off.
const char *update_signatures(void);
// Tries to fetch the signed manifest, as the next update would. Goes back to
// the version before only if the right server itself says this one is broken.
// Does nothing when there is no trial or it has already been decided.
void update_trial_check(void);    // the shell calls it when it is free: can this version still fetch updates?
// "YYYYMMDD.HHMMSS" in UTC, which also orders versions: when tools/publish.py
// built it, or the time of its commit (CMakeLists.txt).
const char *update_version(void); // of the running app
void cmd_update(int argc, char **argv); // the `update` command, called by shell.c
