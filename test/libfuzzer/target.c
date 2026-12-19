/*
 * libFuzzer target: "[user@]host[:port]" taken apart (main/target.h).
 * Built and run by test/fuzz.sh. What the owner types, or a saved host, so
 * not from a server; but it is cheap, and its promise is easy to check:
 * nothing is cut off, so an accepted user and host are exactly what was typed.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "target.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *arg = malloc(size + 1); // exactly as long as the text, so that reading past its end is noticed
    memcpy(arg, data, size);
    arg[size] = '\0';
    char user[TARGET_USER_MAX + 1], host[TARGET_HOST_MAX + 1];
    int port = -1;
    const target_error_t e = target_split(arg, user, host, &port);
    if (e == TARGET_OK) {
        // The user is everything before the first '@', the host what follows up to the first ':'.
        const char *at = strchr(arg, '@'), *rest = at ? at + 1 : arg, *colon = strchr(rest, ':');
        const size_t ulen = at ? (size_t)(at - arg) : 0, hlen = colon ? (size_t)(colon - rest) : strlen(rest);
        if (strlen(user) != ulen || memcmp(user, arg, ulen)) __builtin_trap();
        if (strlen(host) != hlen || memcmp(host, rest, hlen)) __builtin_trap();
        if (port < 1 || port > 65535 || (!colon && port != 22)) __builtin_trap();
        if (colon && strtol(colon + 1, NULL, 10) != port) __builtin_trap();
    } else if (e != TARGET_USER_TOO_LONG && e != TARGET_HOST_TOO_LONG && e != TARGET_BAD) {
        __builtin_trap();
    }
    // Whatever came of it: both are text that fits
    if (!memchr(user, '\0', sizeof(user)) || !memchr(host, '\0', sizeof(host))) __builtin_trap();
    free(arg);
    return 0;
}
