/*
 * "[user@]host[:port]" taken apart. No ESP-IDF in here, so test/run.sh checks
 * it on the PC.
 *
 * shell.c uses it for `ssh` and saved hosts. It is all in this header, as a
 * static inline function, so the PC test can include it without linking any
 * other file of the app.
 */
#pragma once

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define TARGET_USER_MAX 32
#define TARGET_HOST_MAX 64

typedef enum {
    TARGET_OK,
    TARGET_USER_TOO_LONG, // cut short, a user name would be another one
    TARGET_HOST_TOO_LONG, // and a host name another computer
    TARGET_BAD,           // empty, or a port that isn't a number from 1 to 65535
} target_error_t;

// Splits arg into user, host and port (22, the SSH port, if none is given).
// user stays empty if arg has no "user@": the caller may ask for it. Nothing is cut off.
static inline target_error_t target_split(const char *arg, char user[TARGET_USER_MAX + 1], char host[TARGET_HOST_MAX + 1], int *port)
{
    const char *at = strchr(arg, '@');
    const char *rest = at ? at + 1 : arg;
    user[0] = host[0] = '\0';
    *port = 22;
    if (at) {
        if (at - arg > TARGET_USER_MAX) return TARGET_USER_TOO_LONG;
        memcpy(user, arg, at - arg);
        user[at - arg] = '\0';
    }
    const char *colon = strchr(rest, ':');
    const size_t n = colon ? (size_t)(colon - rest) : strlen(rest);
    if (n > TARGET_HOST_MAX) return TARGET_HOST_TOO_LONG;
    memcpy(host, rest, n);
    host[n] = '\0';
    if (colon) {
        char *end;
        const long p = strtol(colon + 1, &end, 10);
        if (end == colon + 1 || *end || p < 1 || p > 65535) return TARGET_BAD;
        *port = (int)p;
    }
    return TARGET_OK;
}
