/*
 * The console: a line editor and a handful of commands.
 *
 * Everything prints through con_printf() into the same terminal that SSH
 * sessions use. One task runs the whole thing: while an SSH session is open,
 * ssh_run() simply hasn't returned yet.
 *
 * A FreeRTOS task is a thread: FreeRTOS, the small operating system inside
 * ESP-IDF, switches between tasks, and each has a stack of a fixed size given
 * when it is made. main.c makes this one (shell_task) with 80 KB, because the
 * SSH key exchange runs in it. A second task here, lock_task, watches for a
 * pause without a key press and runs the lock screen.
 *
 * Works with: keyboard.c (keys_get), term.c (where the text goes), ssh.c,
 * vault.c (the passphrase), vpn.c, net.c and wifi_ui.c (Wi-Fi), update.c,
 * ping.c, target.h (taking "user@host:port" apart) and board.c (settings).
 * Each command is a cmd_... function, listed in COMMANDS near the end.
 * In docs/how-it-works.md this is "line editor, history, commands".
 */
#include <math.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/esp_clk.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ping.h"
#include "target.h"
#include "update.h"
#include "vault.h"
#include "vpn.h"

#define MAX_LINE 256                // longest line you can type, with its '\0'
#define HISTORY  20                 // lines that Up and Down bring back
#define PASS_CAP (PASSPHRASE_MAX + 1)

/* ---- Printing ----------------------------------------------------------- */
// Like printf(), into the terminal. Longer text than the buffer is cut off.
// Other tasks must not call it: the buffers are shared (see ping.c for how a
// task of its own hands its text over).
void con_printf(const char *fmt, ...)
{
    static char text[2048], out[2300]; // only the shell task prints
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    size_t n = 0;
    for (const char *p = text; *p && n < sizeof(out) - 2; p++) {
        if (*p == '\n') out[n++] = '\r'; // a terminal needs both
        out[n++] = *p;
    }
    term_write(out, n);
}

void con_not_saved(void)
{
    con_printf(C_ERR "%s" C_0 "\n", setting_not_saved());
}

/* ---- Line editor -------------------------------------------------------- */
typedef struct { const char *name, *args, *help; void (*run)(int argc, char **argv); } command_t;
static const command_t COMMANDS[];

static char s_line[MAX_LINE]; // the command line being typed, and then run
static char s_history[HISTORY][MAX_LINE];
static int s_history_count;
static char s_typed[MAX_LINE], s_complete[MAX_LINE]; // Tab: what is there, and what all matches have in common
static int s_matches;
// volatile: other tasks read it (shell_running), so the compiler must not keep
// it in a register.
static volatile bool s_running;

// For Tab: called for each command or saved host name. Counts the names that
// start with what was typed, and keeps in s_complete what they all share.
static void match(const char *name, const char *value)
{
    if (strncmp(name, s_typed, strlen(s_typed))) return;
    if (++s_matches == 1) snprintf(s_complete, sizeof(s_complete), "%s", name);
    size_t same = 0;
    while (s_complete[same] && s_complete[same] == name[same]) same++;
    s_complete[same] = '\0';
}

// Tab: complete a command (first word) or a saved host (after that).
static void complete(char *line, int *len, int *pos)
{
    if (*pos != *len) return;
    char *word = strrchr(line, ' ');
    word = word ? word + 1 : line;
    const size_t had = strlen(word);
    if (!had) return;
    strlcpy(s_typed, word, sizeof(s_typed));
    s_matches = 0;
    if (word == line) {
        for (const command_t *c = COMMANDS; c->name; c++) match(c->name, "");
    } else {
        setting_each("hosts", match);
    }
    if (!s_matches) return;
    const int add = snprintf(line + *len, MAX_LINE - *len, "%s%s", s_complete + had, s_matches == 1 ? " " : "");
    *len = *pos = *len + add < MAX_LINE ? *len + add : MAX_LINE - 1;
}

// Draws the prompt and the line again, with the cursor at pos. A long line
// wraps onto more rows, so *drawn_row remembers on which row of it the cursor
// was left, and the next redraw first goes up that far. The escape sequences:
// ESC[nA up n rows, ESC[J clear to the end of the screen, ESC[nC right n
// columns. mask: show the prompt only (a passphrase).
static void redraw(const char *prompt, const char *line, int len, int pos, bool mask, int *drawn_row)
{
    int rows, cols, plen = 0;
    term_get_size(&rows, &cols);
    for (const char *p = prompt; *p; p++) { // prompt width without colour codes
        if (*p == '\x1b') { while (*p && *p != 'm') p++; if (!*p) break; } else if ((*p & 0xc0) != 0x80) plen++;
    }
    if (*drawn_row > 0) con_printf("\x1b[%dA", *drawn_row);
    con_printf("\r\x1b[J%s%s", prompt, mask ? "" : line);
    const int end = plen + (mask ? 0 : len), want = plen + (mask ? 0 : pos);
    if (end && end % cols == 0) con_printf("\n"); // the terminal waits at the margin: move on
    const int up = end / cols - want / cols;
    if (up > 0) con_printf("\x1b[%dA", up);
    con_printf("\r");
    if (want % cols) con_printf("\x1b[%dC", want % cols);
    *drawn_row = want / cols;
}

/* ---- The network's time ------------------------------------------------- */
// A time (seconds since 1970) as words, in the time zone set with `tz`.
static void when(int64_t t, char *out, size_t cap)
{
    const time_t tt = t;
    struct tm tm;
    // strftime() leaves out undefined when the text doesn't fit (a long zone
    // name from `tz`): then without the zone. No date at all for a time
    // localtime_r() can't take (the network's may be anything).
    if (!localtime_r(&tt, &tm))
        snprintf(out, cap, "%lld seconds after 1970", (long long)t);
    else if (!strftime(out, cap, "%A %d %B %Y, %H:%M:%S %Z", &tm) &&
             !strftime(out, cap, "%A %d %B %Y, %H:%M:%S", &tm))
        snprintf(out, cap, "?");
}

// How far apart two times are, in words ("3 days"), whatever the times are:
// the network's time may be wildly off, and a plain subtraction could overflow.
static void gap_text(int64_t net, int64_t then, char *out, size_t cap)
{
    int64_t d;
    if (__builtin_sub_overflow(net, then, &d)) d = net > then ? INT64_MAX : INT64_MIN;
    clock_span(d, out, cap);
}

// Why the clock did not take the network's time, once, above the prompt.
// net.c decides (with clock_rule.c); this only tells. true: it printed something.
static bool time_news(int *drawn_row)
{
    int64_t net, then; // what the network said, and the clock then
    const clock_verdict_t v = net_time_news(&net, &then);
    if (v == CLOCK_TAKE) return false;
    char text[64];
    if (*drawn_row > 0) con_printf("\x1b[%dA", *drawn_row);
    con_printf("\r\x1b[J");
    *drawn_row = 0;
    if (v == CLOCK_JUMP) {
        gap_text(net, then, text, sizeof(text));
        con_printf("The network's time is %s %s than this Tab5's clock, so it was not used. "
                   "See: " C_HI "date" C_0 "\n", text, net > then ? "later" : "earlier");
    } else {
        when(net, text, sizeof(text));
        con_printf("The network's time, %s, is earlier than this version of the app, "
                   "so it was not used.\n", text);
    }
    return true;
}

// The line editor. Reads one line into `line` until Enter: false if it ended
// with Ctrl+C (or Ctrl+D on an empty line). mask: don't show what is typed.
// history: the command prompt, with Up/Down, Tab and news about the clock;
// questions (con_ask) have none of that.
static bool read_line(const char *prompt, char *line, size_t cap, bool mask, bool history)
{
    int len = 0, pos = 0, hist = s_history_count, drawn = 0;
    bool done = false, ok = true;
    if (cap > MAX_LINE) cap = MAX_LINE;
    line[0] = '\0';
    term_discard_output();
    redraw(prompt, line, len, pos, mask, &drawn);
    while (!done) {
        key_event_t k;
        if (!keys_get(&k, 1000)) {
            if (history && time_news(&drawn)) redraw(prompt, line, len, pos, mask, &drawn);
            continue;
        }
        // Ctrl+letter works with or without Shift: 32 makes 'A'..'Z' lower case.
        const bool ctrl = k.mods & MOD_CTRL;
        const uint32_t c = k.cp | (ctrl && k.cp >= 'A' && k.cp <= 'Z' ? 32 : 0);
        if (k.code == KEY_CHAR && ctrl) {
            if (c == 'c') { ok = false; done = true; }
            else if (c == 'd' && len == 0) { ok = false; done = true; }
            else if (c == 'a') pos = 0;
            else if (c == 'e') pos = len;
            else if (c == 'u') { memmove(line, line + pos, len - pos + 1); len -= pos; pos = 0; }
            else if (c == 'k') { len = pos; line[len] = '\0'; }
            else if (c == 'l') { con_printf("\x1b[2J\x1b[H"); drawn = 0; }
            else if (c == 'w') {
                int p = pos;
                while (p > 0 && line[p - 1] == ' ') p--;
                while (p > 0 && line[p - 1] != ' ') p--;
                memmove(line + p, line + pos, len - pos + 1);
                len -= pos - p;
                pos = p;
            }
        } else if (k.code == KEY_CHAR && !(k.mods & MOD_ALT)) {
            // Printable ASCII only: one byte is one column, which redraw() counts on.
            if (k.cp >= 0x20 && k.cp < 0x7f && len < (int)cap - 1) {
                memmove(line + pos + 1, line + pos, len - pos + 1);
                line[pos++] = k.cp;
                len++;
            }
        } else {
            switch (k.code) {
            case KEY_ENTER: done = true; pos = len; break;
            case KEY_BACKSPACE:
                if (pos > 0) { memmove(line + pos - 1, line + pos, len - pos + 1); pos--; len--; }
                break;
            case KEY_DEL: if (pos < len) { memmove(line + pos, line + pos + 1, len - pos); len--; } break;
            case KEY_LEFT: if (pos > 0) pos--; break;
            case KEY_RIGHT: if (pos < len) pos++; break;
            case KEY_HOME: pos = 0; break;
            case KEY_END: pos = len; break;
            case KEY_TAB: if (history) complete(line, &len, &pos); break;
            case KEY_UP: case KEY_DOWN: {
                const int to = hist + (k.code == KEY_UP ? -1 : 1);
                if (!history || to < 0 || to > s_history_count) break;
                hist = to;
                snprintf(line, cap, "%s", hist < s_history_count ? s_history[hist] : "");
                len = pos = strlen(line);
                break;
            }
            default: break;
            }
        }
        redraw(prompt, line, len, pos, mask, &drawn);
    }
    con_printf(ok ? "\n" : "^C\n");
    // Keep the line for Up, unless it is the same as the last one. When full,
    // the oldest goes.
    if (ok && history && len && (!s_history_count || strcmp(s_history[s_history_count - 1], line))) {
        if (s_history_count == HISTORY) memmove(s_history[0], s_history[1], (HISTORY - 1) * MAX_LINE);
        else s_history_count++;
        snprintf(s_history[s_history_count - 1], MAX_LINE, "%s", line);
    }
    return ok;
}

static bool s_no_questions;

void con_questions(bool on) { s_no_questions = !on; }

bool con_ask(const char *prompt, char *out, size_t cap, bool mask)
{
    return !s_no_questions && read_line(prompt, out, cap, mask, false);
}

/* ---- The passphrase ------------------------------------------------------ */
static void wipe(char *p, size_t n) // a plain memset() at the end of a function is optimised away
{
    for (volatile char *v = p; n--;) *v++ = 0;
}

// The command line just run had a secret in it: it goes from the history (Up),
// from Tab's copies and from the line itself. The newest history line is
// always the one just typed (read_line keeps it, or it was the same already).
// The words of the command point into s_line: they are gone too.
static void forget_line(void)
{
    if (s_history_count) wipe(s_history[--s_history_count], MAX_LINE);
    wipe(s_typed, sizeof(s_typed));
    wipe(s_complete, sizeof(s_complete));
    wipe(s_line, sizeof(s_line));
}

// After wrong guesses the next one has to wait, also after a restart (vault.c).
// vTaskDelay() lets other tasks run meanwhile; pdMS_TO_TICKS() turns
// milliseconds into FreeRTOS ticks, its unit of time.
static void wait_turn(void)
{
    unsigned w = vault_wait_seconds();
    if (!w) return;
    con_printf(C_DIM "Wrong guesses make the next one wait: %u s..." C_0, w);
    while (vault_wait_seconds()) vTaskDelay(pdMS_TO_TICKS(200));
    con_printf("\r\x1b[K");
}

// true: the stored passphrase data can't be used, and that was said.
static bool say_damaged(void)
{
    if (!vault_damaged()) return false;
    con_printf(C_ERR "What is stored about the passphrase is damaged" C_0 ", so the keys can't be opened. " C_HI "passphrase forget" C_0 "\n"
               "deletes them and starts over, with new keys.\n");
    return true;
}

// Make sure our keys can be used: ask for the passphrase if there is one.
// false: they stay locked (Ctrl+C). `cancelled` is what to say then.
static bool unlock_or(const char *cancelled)
{
    char pass[PASS_CAP];
    if (say_damaged()) return false;
    while (vault_state() == VAULT_LOCKED) {
        wait_turn();
        const bool asked = con_ask("Passphrase: ", pass, sizeof(pass), true);
        keys_scrub();
        // The lock screen can come up over this prompt (a pause at the start) and
        // take the passphrase itself. What was typed here after that is not a
        // guess: as one it would count as wrong and make the next one wait.
        if (vault_state() != VAULT_LOCKED) {
            wipe(pass, sizeof(pass));
            if (asked) con_printf(C_DIM "Already unlocked, on the lock screen." C_0 "\n");
            return asked;
        }
        if (!asked) {
            wipe(pass, sizeof(pass)); // whatever had been typed by then
            con_printf("%s", cancelled);
            return false;
        }
        if (!pass[0]) continue;
        con_printf(C_DIM "Checking..." C_0);
        const bool ok = vault_unlock(pass);
        wipe(pass, sizeof(pass));
        con_printf("\r\x1b[K%s\n", ok ? C_OK "Unlocked." C_0 : C_ERR "That is not it." C_0);
    }
    return true;
}

static bool unlock(void) { return unlock_or("The keys stay locked. " C_HI "passphrase" C_0 " asks again.\n"); }

// For what decides whom this Tab5 trusts (server keys, updates, saved hosts):
// with a passphrase, only whoever knows it may change that. Not unlocked: nothing happens.
static bool owner(void) { return unlock_or("Nothing has changed.\n"); }

bool shell_unlock(void) { return owner(); }

// Changing or removing it takes the old one, also while unlocked: otherwise a
// moment alone with a running Tab5 would be enough to make its keys readable.
// This and passphrase_set() ask again after a mistake: back at the prompt, the
// next passphrase would be typed as a command, for everyone to see.
static bool know_passphrase(void)
{
    char pass[PASS_CAP];
    bool ok = vault_state() == VAULT_OFF;
    if (!ok && say_damaged()) return false;
    while (!ok) {
        wait_turn();
        const bool asked = con_ask("The passphrase you have now: ", pass, sizeof(pass), true);
        keys_scrub();
        if (!asked) {
            wipe(pass, sizeof(pass));
            con_printf("Nothing has changed.\n");
            return false;
        }
        if (!pass[0]) continue;
        ok = vault_unlock(pass);
        wipe(pass, sizeof(pass));
        if (!ok) con_printf(C_ERR "That is not it." C_0 " Ctrl+C leaves it as it is.\n");
    }
    return true;
}

static void passphrase_set(void)
{
    char pass[PASS_CAP], again[PASS_CAP];
    if (!know_passphrase()) return;
    con_printf("It is asked for at every start, and there is no way to recover it. Somebody who\n"
               "has the Tab5 can try out many on a fast computer: five random words are good.\n");
    while (true) {
        if (!con_ask("New passphrase: ", pass, sizeof(pass), true)) { con_printf("Nothing has changed.\n"); break; }
        if (strlen(pass) < PASSPHRASE_MIN) {
            con_printf("It needs %d characters at least. Ctrl+C leaves everything as it is.\n", PASSPHRASE_MIN);
            continue;
        }
        if (!con_ask("Once more: ", again, sizeof(again), true)) { con_printf("Nothing has changed.\n"); break; }
        if (strcmp(pass, again)) {
            con_printf("Those were different. Ctrl+C leaves everything as it is.\n");
            continue;
        }
        if (strlen(pass) < PASSPHRASE_ADVISED) {
            con_printf(C_DIM "That is short. Somebody who has this Tab5 can try out very many on a fast computer;\n"
                       "%d characters or more, or a few random words, are much safer. It is set anyway." C_0 "\n", PASSPHRASE_ADVISED);
        }
        con_printf(C_DIM "Setting it takes a few seconds..." C_0 "\n");
        if (vault_protect(pass)) con_printf(C_OK "Done." C_0 " The SSH and WireGuard keys are encrypted with it.\n");
        else con_printf(C_ERR "That did not work." C_0 " See: passphrase\n");
        break;
    }
    wipe(pass, sizeof(pass));
    wipe(again, sizeof(again));
    keys_scrub();
}

/* ---- Locking again ---------------------------------------------------------- */
// `lock`, or a pause without a key press, hides the console behind a lock
// screen that takes every key until the passphrase is typed. An SSH session that
// is open goes on running underneath (so a Claude Code session, or a login that
// has to be made again, survives), but its keys and its picture are cut off: the
// keys go to the lock screen (keyboard.c), the picture isn't drawn (screen.c).
// The WireGuard tunnel goes on too, with its key in memory.
#define LOCK_AFTER_DEFAULT 15
static volatile bool s_screen_locked;
static int s_lock_after = LOCK_AFTER_DEFAULT; // minutes; 0: never by itself

static int lock_after_minutes(void) { return s_lock_after; }

static void load_lock_after(void)
{
    char t[8];
    s_lock_after = setting_get(MY_SETTINGS, "lock_after", t, sizeof(t)) ? atoi(t) : LOCK_AFTER_DEFAULT;
    if (s_lock_after < 0 || s_lock_after > 999) s_lock_after = LOCK_AFTER_DEFAULT;
}

// false: there is no passphrase (or it is damaged), so there is nothing to lock with
static bool engage_lock(void)
{
    if (vault_state() == VAULT_OFF || vault_damaged()) return false;
    // Both tasks can get here (`lock` in the shell, the pause in lock_task). The
    // atomic exchange sets the flag and returns what it was in one step, so only
    // one of them goes on.
    if (__atomic_exchange_n(&s_screen_locked, true, __ATOMIC_ACQ_REL)) return true;
    keys_lock(true); // first: nothing typed from here on reaches the console
    voice_stop();    // and the microphone hears nothing more
    screen_cover("Locked");
    vault_lock();
    return true;
}

// The lock screen, in lock_task: draws the passphrase as stars and returns
// once vault_unlock() takes it. Keys come from keys_get_locked(), so nothing
// typed here reaches the console or a session.
static void lock_screen(void)
{
    static char pass[PASS_CAP], last[240];
    char text[240], shown[34];
    int len = 0;
    const char *note = "";
    last[0] = '\0';
    for (;;) {
        const unsigned wait = vault_wait_seconds();
        char waiting[64];
        snprintf(waiting, sizeof(waiting), "Wrong guesses make the next one wait: %u s", wait);
        const int stars = len > 32 ? 32 : len;
        memset(shown, '_', 32);
        memset(shown, '*', stars);
        shown[32] = '\0';
        snprintf(text, sizeof(text), "Locked\n\nPassphrase: %s\n\n%s", shown, wait ? waiting : note);
        if (strcmp(text, last)) { // the screen only needs telling when something changed
            screen_cover(text);
            strcpy(last, text);
        }
        key_event_t k;
        if (!keys_get_locked(&k, 250)) continue;
        const bool ctrl = k.mods & MOD_CTRL;
        const uint32_t c = k.cp | (ctrl && k.cp >= 'A' && k.cp <= 'Z' ? 32 : 0);
        note = "";
        if (k.code == KEY_CHAR && ctrl) {
            if (c == 'u' || c == 'c') { wipe(pass, sizeof(pass)); len = 0; }
        } else if (k.code == KEY_CHAR && !(k.mods & MOD_ALT)) {
            if (k.cp >= 0x20 && k.cp < 0x7f && len < PASS_CAP - 1) pass[len++] = k.cp;
            pass[len] = '\0';
        } else if (k.code == KEY_BACKSPACE) {
            if (len > 0) pass[--len] = '\0';
        } else if (k.code == KEY_ENTER && len > 0 && !wait) {
            screen_cover("Locked\n\nChecking...");
            last[0] = '\0';
            const bool ok = vault_unlock(pass);
            wipe(pass, sizeof(pass));
            len = 0;
            if (ok) break;
            note = "That is not it.";
        }
    }
    wipe(pass, sizeof(pass));
    wipe(text, sizeof(text));
    keys_scrub();
    screen_cover(NULL);
    keys_lock(false);
    s_screen_locked = false;
}

// The task behind locking: five times a second, it checks for `lock` or for
// a pause longer than `lock after`. It never ends.
static void lock_task(void *arg)
{
    int quiet = 0; // after the pause is over but there is nothing to lock: look only now and then, not five times a second
    for (;; vTaskDelay(pdMS_TO_TICKS(200))) {
        if (s_screen_locked) {
            lock_screen();
            quiet = 0;
        } else if (s_lock_after > 0 && keys_idle_ms() > (uint32_t)s_lock_after * 60000U && quiet-- <= 0) {
            // Also when the keys were never unlocked: a session can run on a
            // server's password, and the screen still shows it.
            if (!engage_lock()) quiet = 25;
        }
    }
}

// A session that ended while locked can't be started again before the
// passphrase has been typed: its key is not there.
static void wait_while_locked(void)
{
    while (s_screen_locked) vTaskDelay(pdMS_TO_TICKS(500));
}

static void cmd_lock(int argc, char **argv)
{
    if (argc == 1) {
        if (say_damaged()) return;
        if (!engage_lock()) con_printf("There is no passphrase, so there is nothing to lock with. " C_HI "passphrase set" C_0 " makes one.\n");
        return;
    }
    if (argc >= 2 && !strcmp(argv[1], "after") && argc <= 3) {
        if (argc == 3) {
            const bool off = !strcmp(argv[2], "off");
            char *end;
            const long m = strtol(argv[2], &end, 10);
            if (!off && (end == argv[2] || *end || m < 1 || m > 999)) { con_printf("usage: lock after MINUTES   (1 to 999) or   lock after off\n"); return; }
            if (!owner()) return; // a Tab5 that never locks itself is a decision for whoever has the passphrase
            char t[8];
            snprintf(t, sizeof(t), "%ld", off ? 0 : m);
            if (!setting_set(MY_SETTINGS, "lock_after", t)) {
                con_not_saved();
                return;
            }
            load_lock_after();
        }
        if (s_lock_after) con_printf("Locks itself after %d minute%s without a key press.\n", s_lock_after, s_lock_after == 1 ? "" : "s");
        else con_printf("Doesn't lock itself.\n");
        if (vault_state() == VAULT_OFF) con_printf(C_DIM "There is no passphrase yet, so this has no effect: " C_HI "passphrase set" C_0 "\n");
        return;
    }
    con_printf("usage: lock                 lock now: the passphrase is needed to go on\n"
               "       lock after MINUTES   lock itself after so long without a key press\n"
               "       lock after off       never by itself\n");
}

static void cmd_passphrase(int argc, char **argv)
{
    char a[8];
    if (argc == 2 && !strcmp(argv[1], "set")) { passphrase_set(); return; }
    if (argc == 2 && !strcmp(argv[1], "off")) {
        if (vault_state() != VAULT_OFF) {
            // It said why. Asking once more below would ignore the Ctrl+C.
            if (!know_passphrase()) return;
            if (!vault_off()) con_printf(C_ERR "That did not work." C_0 "\n");
        }
    } else if (argc == 2 && !strcmp(argv[1], "forget")) {
        if (vault_state() == VAULT_OFF) { con_printf("There is no passphrase.\n"); return; }
        con_printf("This deletes the passphrase and this Tab5's SSH and WireGuard keys. New ones are\n"
                   "made when needed (" C_HI "key" C_0 ", " C_HI "vpn" C_0 "): your servers and the hub have to be told.\n");
        con_printf("Saved hosts, their known and pinned keys, " C_HI "auto" C_0 ", " C_HI
                   "voice" C_0 ", the " C_HI "claude" C_0
                   " host and folder,\nand the update host (" C_HI "update from" C_0 ") go too.\n");
        if (!con_ask("Delete them? (yes/no) ", a, sizeof(a), false) || (a[0] | 32) != 'y') return;
        // Whoever forgets it needs no passphrase for anything afterwards. So
        // nothing that decides whom this Tab5 trusts, or where it connects, may
        // stay behind: else a stranger could forget it and quietly send a saved
        // name, `auto`, `voice`, `claude` or the updates to a server of their own. What
        // is left plainly starts over. The VPN settings stay: without them the
        // tunnel, and updates that come through it, would stop until `vpn set`.
        // The passphrase goes last, and only once all of that is gone: whoever
        // pulls the plug in the middle finds it still there.
        bool ok = setting_clear("hosts");
        ok = setting_clear("sshhosts") && ok;
        ok = setting_clear("sshpins") && ok;
        ok = setting_set(MY_SETTINGS, "auto", NULL) && ok;
        ok = setting_set(MY_SETTINGS, "voice", NULL) && ok;
        ok = setting_set(MY_SETTINGS, "claude", NULL) && ok;
        ok = setting_set(MY_SETTINGS, "claude_dir", NULL) && ok;
        ok = setting_set(MY_SETTINGS, "update", NULL) && ok;
        ok = ok && vault_forget();
        if (!ok) con_printf(C_ERR "That did not work." C_0 "\n");
        vpn_restart();
    } else if (argc != 1) {
        con_printf("usage: passphrase           unlock the keys, or see if there is a passphrase\n"
                   "       passphrase set       set or change it\n"
                   "       passphrase off       store the keys without one again\n"
                   "       passphrase forget    you don't know it any more: start over with new keys\n");
        return;
    }
    if (!unlock()) return;
    if (vault_state() == VAULT_OFF) con_printf("No passphrase: whoever has this Tab5 can read its keys. " C_HI "passphrase set" C_0 " changes that.\n");
    else if (lock_after_minutes()) con_printf("The SSH and WireGuard keys are protected, and unlocked until " C_HI "lock" C_0 ", or after %d minute%s without a key press, or the next start.\n", lock_after_minutes(), lock_after_minutes() == 1 ? "" : "s");
    else con_printf("The SSH and WireGuard keys are protected, and unlocked until " C_HI "lock" C_0 " or the next start.\n");
}

/* ---- Commands: SSH ------------------------------------------------------- */
static bool safe_name(const char *s) // host and user names: nothing a shell could misread
{
    for (; *s; s++) if (!isalnum((unsigned char)*s) && !strchr("._-:", *s)) return false;
    return true;
}

// Says so if a name is too long. Cutting it short would connect to somebody
// else, or log in as another user.
static bool too_long(target_error_t bad)
{
    if (bad != TARGET_USER_TOO_LONG && bad != TARGET_HOST_TOO_LONG) return false;
    con_printf(bad == TARGET_USER_TOO_LONG ? "The user name can have %d characters at most.\n" : "The host name can have %d characters at most.\n",
               bad == TARGET_USER_TOO_LONG ? TARGET_USER_MAX : TARGET_HOST_MAX);
    return true;
}

// "[user@]host[:port]" or the name of a saved host
static bool parse_target(const char *arg, ssh_target_t *t)
{
    char saved[110], typed[16] = "";
    if (!strchr(arg, '@') && strlen(arg) <= 15 && setting_get("hosts", arg, saved, sizeof(saved))) {
        strlcpy(typed, arg, sizeof(typed)); // the status bar shows this name, not its address
        arg = saved;
    }
    memset(t, 0, sizeof(*t));
    const target_error_t bad = target_split(arg, t->user, t->host, &t->port);
    if (too_long(bad)) return false;
    if (bad == TARGET_OK && !t->user[0]) {
        char prompt[96];
        snprintf(prompt, sizeof(prompt), "User name on %.40s: ", t->host);
        if (!con_ask(prompt, t->user, sizeof(t->user), false)) return false;
    }
    if (bad != TARGET_OK || !t->user[0] || !t->host[0] || !safe_name(t->host)) {
        con_printf("That doesn't look like user@host or user@host:port\n");
        return false;
    }
    // What the status bar shows: user@ and the name typed (or the host as typed)
    if (typed[0]) snprintf(t->label, sizeof(t->label), "%s@%s", t->user, typed);
    else snprintf(t->label, sizeof(t->label), "%s@%s%s", t->user, t->host, t->port != 22 ? strrchr(arg, ':') : "");
    return true;
}

// Waits up to 20 s for Wi-Fi. false: there is none, and that was said.
static bool need_wifi(void)
{
    if (net_info().state == NET_UP) return true;
    con_printf(C_DIM "Waiting for Wi-Fi..." C_0 "\n");
    if (net_wait_up(20000)) return true;
    con_printf(C_ERR "No Wi-Fi." C_0 " Type " C_HI "wifi" C_0 " to choose a network.\n");
    return false;
}

// Wi-Fi, and the tunnel if the host is behind it. false: not reachable, said why.
static bool need_network(const ssh_target_t *t)
{
    if (!need_wifi()) return false;
    const bool unlocked = unlock(); // if not: a server that takes a password is still possible
    if (!vpn_covers(t->host) || vpn_state() == VPN_UP) return true;
    if (!unlocked) return false;
    con_printf(C_DIM "Waiting for the VPN..." C_0 "\n");
    if (vpn_wait_up(15000)) return true;
    con_printf(C_ERR "The VPN doesn't answer." C_0 " See: vpn\n");
    return false;
}

bool shell_target(const char *arg, ssh_target_t *t) { return parse_target(arg, t) && need_network(t); }
bool shell_parse_target(const char *arg, ssh_target_t *t) { return parse_target(arg, t); }

static void cmd_ssh(int argc, char **argv)
{
    ssh_target_t t;
    if (argc < 2) { con_printf("usage: ssh [user@]host[:port]   or a saved name (see: host)\n"); return; }
    if (parse_target(argv[1], &t) && need_network(&t)) ssh_run(&t, NULL);
    board_log_stacks("after ssh");
}

// The console is one key press away while nothing is connected yet.
static bool key_within(uint32_t ms)
{
    key_event_t k;
    return keys_get(&k, ms);
}

static char *harmless(char *s); // below, with the host list

// Says why `auto` stopped, and when: a Tab5 found at its console hours later
// should tell whether a key, the server or the network put it there. No time
// before the clock is set: it would say 1970.
static void auto_stopped(const char *name, const char *why)
{
    char at[24] = "", n[16];
    const time_t now = time(NULL);
    struct tm tm;
    if (now >= 1767225600 && localtime_r(&now, &tm)) // 2026-01-01: later than this firmware
        strftime(at, sizeof(at), " at %H:%M %Z", &tm);
    snprintf(n, sizeof(n), "%s", name);
    con_printf(C_DIM "Stopped connecting by itself%s: %s." C_0 " " C_HI "auto %s" C_0
                     " starts it again.\n",
               at, why, harmless(n));
}

// Connect to the host chosen with `auto`, and again whenever the connection
// drops or the session there breaks off (its computer or service restarts).
// Returns when you end the session, press a key while it is waiting, or
// when trying again makes no sense.
// esp_timer_get_time() is microseconds since the start, so 60000000 is a minute.
static void auto_session(void)
{
    char name[16], saved[110];
    ssh_target_t t;
    if (!setting_get(MY_SETTINGS, "auto", name, sizeof(name)) || !setting_get("hosts", name, saved, sizeof(saved)) ||
        !strchr(saved, '@') || !parse_target(name, &t)) return;
    for (int wait = 2;; wait = wait * 2 < 30 ? wait * 2 : 30) { // 2, 4, 8, 16, then 30 s
        wait_while_locked();
        con_printf("\n" C_DIM "Connecting to %s by itself. Any key: stop and use the console." C_0 "\n", name);
        const int64_t t0 = esp_timer_get_time();
        while (net_info().state != NET_UP || (vpn_covers(t.host) && vpn_state() != VPN_UP)) {
            if (key_within(200)) {
                auto_stopped(name, "a key was pressed");
                return;
            }
            if (net_info().state == NET_FAILED) {
                auto_stopped(name, "the Wi-Fi chip did not start");
                return;
            }
            if (net_info().state == NET_IDLE && esp_timer_get_time() - t0 > 40000000) { // no network we know
                wifi_screen();
                if (net_info().state != NET_UP) {
                    auto_stopped(name, "no Wi-Fi it knows");
                    return;
                }
            }
        }
        wait_while_locked(); // the key is needed
        update_trial_check(); // before the session, which may last for hours
        const ssh_result_t r = ssh_run(&t, NULL);
        board_log_stacks("after ssh");
        // A refused signature won't change by trying again (see app.h): like a refusal
        if (r == SSH_ENDED) {
            auto_stopped(name, "the session ended without an error");
            return;
        }
        if (r == SSH_REFUSED || r == SSH_SIGNATURE_REFUSED) {
            auto_stopped(name, "the server refused");
            return;
        }
        if (esp_timer_get_time() - t0 > 60000000) wait = 2; // it had worked for a while: try again soon
        if (key_within(wait * 1000)) {
            auto_stopped(name, "a key was pressed");
            return;
        }
    }
}

static void cmd_auto(int argc, char **argv)
{
    char name[16], saved[110];
    // Whom to log in to by itself, with this Tab5's key, is a matter of trust: only with the passphrase
    if (argc == 2 && !strcmp(argv[1], "off")) {
        if (!owner()) return;
        if (!setting_set(MY_SETTINGS, "auto", NULL)) {
            con_not_saved();
            return;
        }
    } else if (argc == 2) {
        if (strlen(argv[1]) > 15 || !setting_get("hosts", argv[1], saved, sizeof(saved)) || !strchr(saved, '@')) {
            con_printf("First save it, with its user name: host add %.15s user@address\n", argv[1]);
            return;
        }
        if (!owner()) return;
        if (!setting_set(MY_SETTINGS, "auto", argv[1])) {
            con_not_saved();
            return;
        }
    }
    if (setting_get(MY_SETTINGS, "auto", name, sizeof(name))) con_printf("Connects to " C_HI "%s" C_0 " at startup, and again after a drop.\n", name);
    else con_printf("Doesn't connect by itself.   auto NAME   turns it on for a saved host.\n");
    if (argc == 2 && strcmp(argv[1], "off") && unlock()) auto_session();
}

// Which saved host may get the microphone (push-to-talk, docs/design-voice.md).
// Like `auto`, a matter of trust: only with the passphrase, or someone at an
// unlocked console could send what the room says to a server of their own.
static void cmd_voice(int argc, char **argv)
{
    char name[16], saved[110];
    if (argc == 2 && !strcmp(argv[1], "off")) {
        if (!owner()) return;
        if (!setting_set(MY_SETTINGS, "voice", NULL)) {
            con_not_saved();
            return;
        }
    } else if (argc == 2) {
        if (strlen(argv[1]) > 15 || !setting_get("hosts", argv[1], saved, sizeof(saved)) ||
            !strchr(saved, '@')) {
            con_printf("First save it, with its user name: host add %.15s user@address\n", argv[1]);
            return;
        }
        if (!owner()) return;
        if (!setting_set(MY_SETTINGS, "voice", argv[1])) {
            con_not_saved();
            return;
        }
    } else if (argc != 1) {
        con_printf(
            "usage: voice           which host hears you\n"
            "       voice NAME      a saved host: in sessions there, hold Ctrl+Space and speak\n"
            "       voice off       nobody\n");
        return;
    }
    if (setting_get(MY_SETTINGS, "voice", name, sizeof(name)))
        con_printf("In sessions to " C_HI "%s" C_0
                   ", hold Ctrl+Space and speak: it hears you while you hold it.\n",
                   name);
    else
        con_printf("No host hears you.   voice NAME   lets a saved host do so, while you hold "
                   "Ctrl+Space.\n");
}

// setting_each() callbacks for `host`. A pin is stored as "type fingerprint
// host:port" (see ssh.c). Whoever had the Tab5 could have changed the flash:
// control characters in what is read back become '?', as in ssh.c's harmless().
static char *harmless(char *s)
{
    for (char *c = s; *c; c++)
        if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = '?';
    return s;
}
static void print_host(const char *name, const char *value)
{
    char n[16], v[160];
    snprintf(n, sizeof(n), "%s", name);
    snprintf(v, sizeof(v), "%s", value);
    con_printf("  " C_HI "%-16s" C_0 "%s\n", harmless(n), harmless(v));
}
static void print_pin(const char *slot, const char *value)
{
    char type[32], fp[64], where[100];
    if (sscanf(value, "%31s %63s %99s", type, fp, where) == 3)
        con_printf("  %s  %s %s\n", harmless(where), harmless(type), harmless(fp));
}

// A saved name or host[:port], without asking for a user name: for what concerns the server only
static bool server_target(const char *arg, ssh_target_t *t)
{
    // Room for any word of a typed line: cut short, "user@host:2222" became port 2
    char with_user[MAX_LINE + 2], saved[110];
    if (strchr(arg, '@') || setting_get("hosts", arg, saved, sizeof(saved)))
        return parse_target(arg, t);
    snprintf(with_user, sizeof(with_user), "x@%s", arg);
    return parse_target(with_user, t);
}

static void cmd_host(int argc, char **argv)
{
    ssh_target_t t;
    if ((argc == 5 && !strcmp(argv[1], "pin")) || (argc == 3 && !strcmp(argv[1], "unpin"))) {
        // These decide whom we trust: with a passphrase, only its owner may change them
        if (!server_target(argv[2], &t) || !unlock()) return;
        if (argc == 5) {
            ssh_pin_host(t.host, t.port, argv[3], argv[4]);
            return;
        }
        // Another server's pin in the place of this one's: ssh.c has said whose, nothing more to say
        const ssh_removal_t r = ssh_unpin_host(t.host, t.port);
        if (r == SSH_REMOVED)
            con_printf("%s port %d is no longer pinned.\n", t.host, t.port);
        else if (r == SSH_NONE_SAVED)
            con_printf("%s port %d wasn't pinned.\n", t.host, t.port);
        else if (r == SSH_REMOVE_FAILED)
            con_not_saved();
        return;
    }
    if (argc == 4 && !strcmp(argv[1], "add")) {
        if (strlen(argv[2]) > 15) { con_printf("The name can have 15 characters at most.\n"); return; }
        // ssh takes a word with @ as user@host, never as a saved name
        if (strchr(argv[2], '@')) {
            con_printf("The name can't have an @ in it.\n");
            return;
        }
        // Better now than at its first use: what ssh would refuse is not saved
        const target_error_t bad = target_split(argv[3], t.user, t.host, &t.port);
        if (too_long(bad)) return;
        if (bad != TARGET_OK || !t.host[0] || !safe_name(t.host)) {
            con_printf("That doesn't look like user@host or user@host:port\n");
            return;
        }
        if (!owner()) return; // a saved name can stand for another computer
        if (strlen(argv[3]) > 105) { // setting_each() could not show it
            con_printf("That is too long.\n");
            return;
        }
        if (!setting_set("hosts", argv[2], argv[3])) {
            con_not_saved();
            return;
        }
        con_printf("Saved. Connect with: ssh %s\n", argv[2]);
    } else if (argc == 3 && !strcmp(argv[1], "rm")) {
        if (owner() && !setting_set("hosts", argv[2], NULL)) con_not_saved();
    } else if (argc == 2 && !strcmp(argv[1], "known")) {
        ssh_list_known(); // like the list below, without the passphrase: it changes nothing
    } else {
        con_printf("Saved hosts:\n");
        setting_each("hosts", print_host);
        con_printf("Pinned server keys:\n");
        setting_each("sshpins", print_pin);
        con_printf(C_DIM "  host add NAME user@address[:port]     host rm NAME\n"
                   "  host pin NAME TYPE KEY|SHA256:...      host unpin NAME" C_0 "\n");
        con_printf(C_DIM "  host known: every saved server key" C_0 "\n");
    }
}

static void cmd_forget_host(int argc, char **argv)
{
    ssh_target_t t;
    if (argc < 2) { con_printf("usage: forget-host host[:port]\n"); return; }
    if (server_target(argv[1], &t) && owner()) { // the next connection would trust whatever answers
        // As for unpin: another server's key in its place was named by ssh.c
        const ssh_removal_t r = ssh_forget_host(t.host, t.port);
        if (r == SSH_REMOVED)
            con_printf("Forgot the saved key of %s port %d.\n", t.host, t.port);
        else if (r == SSH_NONE_SAVED)
            con_printf("No key of %s port %d was saved.\n", t.host, t.port);
        else if (r == SSH_REMOVE_FAILED)
            con_not_saved();
        if (ssh_pinned(t.host, t.port)) con_printf("Its pinned key stays: " C_HI "host unpin" C_0 " removes that.\n");
    }
}

static void cmd_key(int argc, char **argv)
{
    if (!unlock()) return;
    if (argc == 2 && !strcmp(argv[1], "new")) {
        char a[8];
        if (con_ask("Replace this Tab5's key? Servers that know the old one will stop accepting it. (yes/no) ", a, sizeof(a), false) &&
            (a[0] | 32) == 'y') ssh_new_key();
        return;
    }
    ssh_show_key();
}

// Claude Code needs a full computer, so it runs on one and this is its
// screen and keyboard. In tmux (if installed) the session survives losing
// Wi-Fi: run `claude` again and it is where you left it.
static void cmd_claude(int argc, char **argv)
{
    char where[110], dir[100], command[640];
    if (argc >= 2) {
        // What can't be read back below would be lost without a word: the folder would become ~
        if (strlen(argv[1]) >= sizeof(where) || (argc >= 3 && strlen(argv[2]) >= sizeof(dir))) {
            con_printf("That is too long.\n");
            return;
        }
        if (!owner()) return; // it decides which computer this Tab5 connects to
        if (!setting_set(MY_SETTINGS, "claude", argv[1]) || !setting_set(MY_SETTINGS, "claude_dir", argc >= 3 ? argv[2] : NULL)) {
            con_not_saved();
            return;
        }
    }
    if (!setting_get(MY_SETTINGS, "claude", where, sizeof(where))) {
        con_printf("Runs Claude Code on another computer over SSH, and remembers where:\n"
                   "  " C_HI "claude user@host [folder]" C_0 "     the first time\n"
                   "  " C_HI "claude" C_0 "                        from then on\n"
                   "That computer needs an SSH server and Claude Code (and tmux, to keep\n"
                   "sessions alive when the connection drops).\n");
        return;
    }
    if (!setting_get(MY_SETTINGS, "claude_dir", dir, sizeof(dir))) strcpy(dir, "~");
    for (const char *p = dir; *p; p++) { // it goes into a shell command on the other side
        if (!isalnum((unsigned char)*p) && !strchr("~/._-", *p)) { con_printf("Folder names may only have letters, digits and ~ / . _ -\n"); return; }
    }
    ssh_target_t t;
    if (!parse_target(where, &t) || !need_network(&t)) return;
    snprintf(command, sizeof(command),
             "exec \"${SHELL:-/bin/sh}\" -lic 'cd %s || exit; export COLORTERM=truecolor; "
             "command -v claude >/dev/null || { echo \"Claude Code is not installed here.\"; exit 1; }; "
             "if command -v tmux >/dev/null; then "
             "exec tmux -L tab5 -T 256,RGB new-session -A -s claude -e COLORTERM=truecolor claude "
             "\\; set -s escape-time 10 \\; set -g status off; "
             "else exec claude; fi'", dir);
    ssh_run(&t, command);
    board_log_stacks("after ssh");
}

/* ---- Commands: Wi-Fi ------------------------------------------------------ */
static void cmd_wifi(int argc, char **argv)
{
    if (net_info().state == NET_FAILED) con_printf(C_ERR "The Wi-Fi chip did not start" C_0 " (see the serial log).\n");
    else wifi_screen();
}

static void cmd_vpn(int argc, char **argv)
{
    char key[48], addr[20], endpoint[80], network[24], psk[64];
    const bool is_psk = argc >= 2 && !strcmp(argv[1], "psk");
    if (is_psk && argc >= 3 && strcmp(argv[2], "off")) {
        // A key typed after the command was shown on the screen, kept in the
        // scrollback and the history, and printed over USB by Ctrl+T: it is
        // taken from all of them instead of being used.
        forget_line();
        con_printf("\x1b[2J\x1b[3J\x1b[H" C_ERR "Not like that:" C_0
                   " a key typed after the command is shown, and kept for Up.\n"
                   "It is cleared from the screen and the history. Type " C_HI "vpn psk" C_0
                   " alone: it asks for the key\n"
                   "without showing it.\n");
        return;
    }
    if (!unlock()) return;
    bool changed = false;
    if (argc >= 2 && !strcmp(argv[1], "set")) {
        if (argc != 6 || !vpn_valid(argv[2], argv[3], argv[4], argv[5])) {
            con_printf("That isn't right. Example:\n  vpn set 192.0.2.5 <the hub's public key> hub.example.com:51820 192.0.2.0/24\n"
                       "The network has to contain our own address.\n");
            return;
        }
        if (!vpn_set(argv[2], argv[3], argv[4], argv[5])) {
            con_not_saved();
            return;
        }
        changed = true;
    } else if (is_psk) {
        const bool off = argc == 3; // anything else after "psk" was refused above
        if (argc > 3) {
            con_printf("usage: vpn psk       asks for the preshared key\n"
                       "       vpn psk off   removes it\n");
            return;
        }
        if (!off) { // masked like a passphrase, and wiped as one
            const bool asked =
                con_ask("Preshared key (as wg genpsk printed it): ", psk, sizeof(psk), true);
            keys_scrub();
            if (!asked || !psk[0]) {
                wipe(psk, sizeof(psk));
                con_printf("Nothing has changed.\n");
                return;
            }
        }
        const bool taken = vpn_set_psk(off ? NULL : psk);
        wipe(psk, sizeof(psk));
        if (!taken) {
            con_printf("That isn't right. A preshared key is 32 bytes in base64, as " C_HI
                       "wg genpsk" C_0 " prints it.\n"
                       "Nothing has changed.\n");
            return;
        }
        changed = vpn_state() != VPN_NONE; // with no tunnel there is nothing to wait for
    }
    if (changed) {
        con_printf(C_DIM "Connecting..." C_0 "\n");
        vTaskDelay(pdMS_TO_TICKS(1500)); // let it drop the old tunnel first
        vpn_wait_up(10000);
    }
    if (vpn_public_key(key, sizeof(key))) con_printf("This Tab5's WireGuard public key, for the hub:\n  " C_HI "%s" C_0 "\n", key);
    bool tunnel = setting_get("vpn", "endpoint", endpoint, sizeof(endpoint));
    tunnel = tunnel && setting_get("vpn", "addr", addr, sizeof(addr));
    tunnel = tunnel && setting_get("vpn", "net", network, sizeof(network));
    if (tunnel) {
        con_printf("Tunnel to %s: %s. We are %s; %s goes through it.\n", endpoint,
                   vpn_state() == VPN_UP ? C_OK "up" C_0 : C_ERR "no answer" C_0, addr, network);
    } else {
        con_printf("No tunnel yet: vpn set OUR-ADDRESS HUB-KEY HUB:PORT NETWORK/BITS\n");
    }
    // Only whether there is one: the key itself is a secret, like our private key
    const secret_t have = vpn_psk();
    const char *damaged =
        C_ERR "The preshared key is damaged." C_0 " vpn psk (asks for it) or vpn psk off\n";
    // An older version would start the tunnel without it, and the hub would
    // refuse it: if updates come through the tunnel, that version can't update.
    if (have == SECRET_OK) {
        con_printf("With a preshared key. " C_DIM "Versions before " VPN_PSK_SINCE
                   " (0.2.0 among them) know none:\n"
                   "before going back to one, vpn psk off, and remove it on the hub too." C_0 "\n");
    }
    if (have == SECRET_BAD) con_printf("%s", damaged);
    if (have == SECRET_NONE && tunnel) con_printf(C_DIM "No preshared key: vpn psk" C_0 "\n");
}

static void cmd_ping(int argc, char **argv)
{
    if (argc < 2) { con_printf("usage: ping host\n"); return; }
    if (need_wifi()) ping_run(argv[1]);
}

/* ---- Commands: this board --------------------------------------------------- */
// Also the greeting at start. Internal RAM is the chip's own fast memory, a
// few hundred KB; PSRAM is 32 MB of extra RAM, larger but slower, used for big
// buffers such as the frame buffer. L is a small drawing of the Tab5, shown on
// the left of the rows.
static void cmd_info(int argc, char **argv)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    const battery_t b = board_battery();
    const net_info_t n = net_info();
    const uint32_t up = esp_timer_get_time() / 1000000;
    int rows, cols;
    term_get_size(&rows, &cols);
    const char *L[] = {" ▗▄▄▄▄▄▄▄▄▄▖ ", " ▐ >_      ▌ ", " ▐         ▌ ", " ▝▀▀▀▀▀▀▀▀▀▘ ",
                       " ▟▒▒▒▒▒▒▒▒▒▙ ", " ▜▒▒▒▒▒▒▒▒▒▛ ", "             ", "             ",
                       "             ", "             "};
    int used, room;
#define ROW(i, label, ...) do { con_printf("\x1b[38;2;255;112;67m%s" C_0 "  " C_HI "%-9s" C_0, L[i], label); con_printf(__VA_ARGS__); con_printf("\n"); } while (0)
    ROW(0, "board", "M5Stack Tab5, keyboard %s", keyboard_present() ? "attached" : "not attached");
    ROW(1, "chip", "ESP32-P4 rev %d.%d, %d cores, %d MHz", chip.revision / 100, chip.revision % 100, chip.cores, esp_clk_cpu_freq() / 1000000);
    ROW(2, "memory", "%u KB internal and %.1f MB PSRAM free", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024,
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1048576.0);
    ROW(3, "screen", "%d x %d characters (%s font)", cols, rows, screen_font_name());
    if (n.state == NET_UP) ROW(4, "wi-fi", "%s, %s, %d dBm", n.ssid, n.ip, n.rssi);
    else ROW(4, "wi-fi", n.state == NET_STARTING || n.state == NET_JOINING ? "connecting..." : "not connected");
    // Volts, amps and watts as a USB power meter shows them; the direction is
    // the battery's: "in" while it charges, "out" while it gives.
    const char *way = fabsf(b.amps) < 0.005f ? "" : b.amps < 0 ? " in" : " out";
    const char *state = b.charging                  ? ", charging"
                        : b.usb && b.percent == 100 ? ", full, on USB"
                        : b.usb                     ? ", on USB"
                                                    : "";
    if (b.valid)
        ROW(5, "power", "%.2f V, %.2f A%s, %.1f W, %d %%%s", b.volts, fabsf(b.amps), way,
            fabsf(b.volts * b.amps), b.percent, state);
    else ROW(5, "power", "no battery reading");
    ROW(6, "uptime", "%lu h %lu min, ESP-IDF %s", (unsigned long)up / 3600, (unsigned long)up / 60 % 60, esp_get_idf_version());
    ROW(7, "version", "%s%s", update_version(), update_on_trial() ? ", on trial (see: update)" : "");
    if (update_signatures())
        ROW(8, "updates", "need two signatures, %s", update_signatures());
    else
        ROW(8, "updates", "off (built without signing keys)");
    // When it is full, nothing new can be saved (docs/troubleshooting.md)
    if (setting_room(&used, &room)) {
        const char *note = used * 10 >= room * 9 ? ", nearly full (see troubleshooting)" : "";
        ROW(9, "settings", "%d of %d entries used%s", used, room, note);
    } else {
        ROW(9, "settings", "no reading");
    }
#undef ROW
}

// argv NULL: called by `tz`, only to show the time in the new zone.
static void cmd_date(int argc, char **argv)
{
    char text[64], span[32], a[8];
    const time_t now = time(NULL);
    when(now, text, sizeof(text));
    con_printf("%s\n", text);
    int64_t net;
    if (!argv || !net_time_refused(&net)) return; // tz shows the time only
    when(net, text, sizeof(text));
    gap_text(net, now, span, sizeof(span));
    con_printf("The network says %s: %s %s.\n", text, span, net > now ? "later" : "earlier");
    if (con_ask("Set the clock to the network's time? (yes/no) ", a, sizeof(a), false) &&
        (a[0] | 32) == 'y' && net_time_take()) {
        con_printf("The clock is set.\n");
    } else {
        con_printf("Nothing has changed.\n");
    }
}

static void cmd_tz(int argc, char **argv)
{
    if (argc < 2) {
        con_printf("usage: tz ZONE   for example  EST5EDT,M3.2.0,M11.1.0  (US Eastern)\n"
                   "                              PST8PDT,M3.2.0,M11.1.0  (US Pacific)\n"
                   "                              CET-1CEST,M3.5.0,M10.5.0/3  (Central Europe)\n");
        return;
    }
    if (!board_set_tz(argv[1])) con_not_saved(); // it is used until the next start all the same
    cmd_date(0, NULL);
}

static void cmd_font(int argc, char **argv)
{
    bool saved = true;
    const bool ok = argc == 2 && (!strcmp(argv[1], "+") || !strcmp(argv[1], "-")) &&
                    screen_font_step(argv[1][0] == '+' ? 1 : -1, &saved);
    if (!ok) {
        con_printf("usage: font + | font -     (now %s; also Ctrl+Alt with + and -)\n",
                   screen_font_name());
        return;
    }
    if (!saved) con_not_saved(); // the new font holds until the next start
}

static void cmd_usb(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "keys") && (!strcmp(argv[2], "off") || !strcmp(argv[2], "on"))) {
        const bool on = !strcmp(argv[2], "on");
        // Switching it on again is what somebody who can only reach the cable would want: it takes the passphrase
        if (on && !keys_usb_on() && !know_passphrase()) return;
        if (!keys_usb(on)) con_not_saved(); // it is switched all the same, until the next start
    } else if (argc != 1 && !(argc == 2 && !strcmp(argv[1], "keys"))) {
        con_printf("usage: usb keys          typing over the USB cable: on or off\n"
                   "       usb keys off      nothing typed over USB is accepted, and the screen can't be read over it\n"
                   "       usb keys on       back (type this on the Tab5's keyboard, with the passphrase if there is one)\n");
        return;
    }
    if (keys_usb_on()) con_printf("Typing over USB is " C_OK "on" C_0 ". " C_HI "usb keys off" C_0 " switches it off.\n");
    else con_printf("Typing over USB is " C_ERR "off" C_0 ": the keyboard works, the cable doesn't. " C_HI "usb keys on" C_0 " switches it on.\n");
}

static void cmd_flip(int argc, char **argv)
{
    if (!screen_flip()) con_not_saved();
}
static void cmd_clear(int argc, char **argv) { con_printf("\x1b[2J\x1b[3J\x1b[H"); }

static void cmd_restart(int argc, char **argv)
{
    // The pause gives the drawing task (screen.c) time to show the text.
    con_printf("Restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

static void cmd_keys(int argc, char **argv)
{
    // clang-format off
    con_printf(C_HI "  Aa" C_0 "                     hold: Shift   tap: one capital   double tap: caps lock\n"
               C_HI "  Sym" C_0 "                    the symbol at the top right of a key\n"
               C_HI "  Sym + 1..0 - +" C_0 "         F1 .. F12\n"
               C_HI "  Sym + arrows" C_0 "           Page Up, Page Down, Home, End\n"
               C_HI "  Sym + Backspace" C_0 "        Insert\n"
               C_HI "  Sym + Aa + up/down" C_0 "     scroll back through earlier text\n"
               C_HI "  Ctrl + Alt + + / -" C_0 "     bigger / smaller text\n"
               C_HI "  Ctrl + Alt + up/down" C_0 "   screen brightness\n"
               C_HI "  Ctrl + Alt + Del" C_0 "       drop the SSH connection\n"
               C_HI "  Alt + Enter" C_0 "            new line without sending (Claude Code)\n");
    // clang-format on
}

static void cmd_help(int argc, char **argv)
{
    for (const command_t *c = COMMANDS; c->name; c++) {
        con_printf("  " C_HI "%-12s" C_0 "%-31s" C_DIM "%s" C_0 "\n", c->name, c->args, c->help);
    }
}

// Every command: its name, its arguments and a few words for `help`, and the
// function that runs it (with argc/argv as in a C main()). A new command is
// one more line here. The list ends with an empty entry.
static const command_t COMMANDS[] = {
    {"ssh", "[user@]host[:port] | name", "open a session on another computer", cmd_ssh},
    {"claude", "[user@host [folder]]", "Claude Code, running on another computer", cmd_claude},
    {"host", "[known | add | rm | pin ...]", "saved hosts, known and pinned server keys", cmd_host},
    {"key", "[new]", "this Tab5's public key, to log in without a password", cmd_key},
    {"passphrase", "[set | off | forget]", "protect this Tab5's keys", cmd_passphrase},
    {"lock", "[after MINUTES|off]", "lock now, or after a pause", cmd_lock},
    {"usb", "keys [on | off]", "typing over the USB cable", cmd_usb},
    {"forget-host", "host[:port]", "accept a server's new identity", cmd_forget_host},
    {"wifi", "", "Wi-Fi settings", cmd_wifi},
    {"vpn", "[set ... | psk [off]]", "WireGuard tunnel", cmd_vpn},
    {"auto", "[NAME | off]", "connect to a saved host by itself", cmd_auto},
    {"voice", "[NAME | off]", "who hears you while you hold Ctrl+Space", cmd_voice},
    {"update", "[from NAME | keep | back]", "new version of this app, over the network",
     cmd_update},
    {"ping", "host", "is it reachable?", cmd_ping},
    {"info", "", "about this machine", cmd_info},
    {"date", "", "the time, and the network's if it differs", cmd_date},
    {"tz", "ZONE", "time zone", cmd_tz},
    {"font", "+ | -", "text size", cmd_font},
    {"flip", "", "turn the picture upside down", cmd_flip},
    {"keys", "", "what the special keys do", cmd_keys},
    {"clear", "", "empty the screen", cmd_clear},
    {"restart", "", "start the Tab5 again", cmd_restart},
    {"help", "", "this list", cmd_help},
    {0},
};

bool shell_running(void) { return s_running; }

// The console's task (made in main.c). Greets, starts lock_task, connects by
// itself if `auto` says so, then reads one command line after another for ever.
void shell_task(void *arg)
{
    con_printf("\n");
    cmd_info(0, NULL);
    con_printf("\nType " C_HI "help" C_0 " for commands, " C_HI "keys" C_0 " for the special keys.\n\n");
    if (board_settings_were_reset()) {
        con_printf(C_ERR "All settings were lost:" C_0 " the settings memory could not be read and was\n"
                   "erased. Wi-Fi, saved servers, the passphrase and this Tab5's keys are gone.\n"
                   "Join Wi-Fi again (" C_HI "wifi" C_0 "). The Tab5 has new keys now: give your servers the\n"
                   "one " C_HI "key" C_0 " shows, and the hub the one " C_HI "vpn" C_0 " shows. Each server's own key is\n"
                   "asked about again, as at a first connection.\n\n");
    }
    load_lock_after();
    xTaskCreate(lock_task, "lock", 16384, NULL, 4, NULL); // takes the passphrase while the console is hidden: Argon2 needs the stack
    s_running = true;
    if (unlock()) auto_session();
    for (;;) {
        status_left("");
        update_trial_check();
        if (!read_line("\x1b[1;38;2;255;112;67mtab5" C_0 " > ", s_line, sizeof(s_line), false,
                       true))
            continue;
        // Words are split at spaces, with no quoting; more than 8 are dropped.
        char *argv[8], *save = NULL;
        int argc = 0;
        for (char *w = strtok_r(s_line, " ", &save); w && argc < 8; w = strtok_r(NULL, " ", &save))
            argv[argc++] = w;
        if (!argc) continue;
        const command_t *c = COMMANDS;
        while (c->name && strcmp(c->name, argv[0])) c++;
        if (c->name) c->run(argc, argv);
        else con_printf("%s: no such command (try " C_HI "help" C_0 ")\n", argv[0]);
    }
}
