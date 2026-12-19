/*
 * Which time from the network the clock may take. Plain C, tested on the PC.
 *
 * The network's time is not authenticated, so a hostile Wi-Fi can send any
 * time it likes. A time far in the future would do lasting harm: WireGuard
 * handshakes carry the time, and the hub refuses every handshake older than
 * the newest it has seen, until its tunnel is reset.
 *
 * The time comes by SNTP (Simple Network Time Protocol): the Tab5 asks a time
 * server and takes its answer, with no way to check who sent it. net.c asks
 * these functions before the clock takes an answer, and shell.c's `date`
 * shows what was refused. test/run.sh checks them on the PC.
 * docs/how-it-works.md, "Time", explains the rule in words.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CLOCK_STEP_MAX  (24 * 60 * 60)      // seconds a known clock may move without asking you
#define CLOCK_FIRST_MAX (30 * 24 * 60 * 60) // an unknown clock: seconds after the build it may start at

typedef enum {
    CLOCK_TAKE,      // set the clock to it
    CLOCK_JUMP,      // too far from a known clock: only if you say so (date)
    CLOCK_TOO_EARLY, // earlier than this version of the app was built: never
} clock_verdict_t;

// net: the network's time; now: the clock's; floor: clock_floor(). Seconds
// since 1970. known: the clock has a time we trust (the clock chip had kept
// it, or an earlier network time was taken). A clock earlier than floor counts
// as unknown, because it is surely wrong.
//
// moved: how far the network has moved the clock chip in all (clock_moved()),
// since it last started from nothing or you said yes in `date`. The clock
// chip keeps what the network set, and each start begins from it: without
// this, a hostile network could move it a day further at every start.
//
// Known: at most a day from now, and at most a day from where the clock would
// be had the network never moved it. Unknown: from the floor up to
// CLOCK_FIRST_MAX after it. Anything else only if you say so.
clock_verdict_t clock_judge(int64_t net, int64_t now, bool known, int64_t floor, int64_t moved);

// The new moved after the clock took net where it would have been at now.
// known false: the clock started from nothing, or you said yes to the time in
// `date`. Then it begins again at 0.
int64_t clock_moved(int64_t moved, int64_t net, int64_t now, bool known);

// The earliest time the clock may ever show, in seconds since 1970.
// No time can be earlier than the build of the running app. version is its
// version, "YYYYMMDD.HHMMSS" in UTC, a time before the build; date is __DATE__
// from the build ("Dec 18 2026", or "" when left out), for versions of another
// form. Never earlier than CLOCK_FLOOR_MIN.
int64_t clock_floor(const char *version, const char *date);
#define CLOCK_FLOOR_MIN 1796083200 // 1 December 2026: no build with this rule is older

// A length of time in words, rounded down: "3 days", "30 hours", "1 second".
// The sign is ignored.
void clock_span(int64_t seconds, char *out, size_t cap);
