/*
 * The `ping` command (ping.c): checks whether another computer answers on the
 * network. shell.c calls it; it prints to the console through con_printf().
 */
#pragma once

// Looks up the name (IPv4 only), sends four pings and prints each answer or
// timeout to the console. Blocks the calling task until they are done (about
// 4 s, longer if nothing answers).
void ping_run(const char *host); // four pings, printed to the console
