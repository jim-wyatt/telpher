// Installing a new version of this app over the network.
#pragma once

#include <stdbool.h>

void update_start(void);          // call once at startup, before screen and network
bool update_on_trial(void);       // a new version that has not proved itself yet
void update_trial_check(void);    // the shell calls it when it is free: can this version still fetch updates?
const char *update_version(void); // of the running app
void cmd_update(int argc, char **argv);
