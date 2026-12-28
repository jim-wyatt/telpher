/*
 * PC test of main/wifi_ui.c, the Wi-Fi settings screen; run by test/run.sh
 * (unit mode).
 *
 * wifi_ui.c is built unchanged, as on the Tab5, with the real statusbar.c (the
 * signal bars) and the real terminal (term.c and libvterm): what the screen
 * prints goes into the terminal, and a test reads the screen back as text.
 * This file fakes the rest: the keys (a script), con_ask() (scripted answers,
 * as the console's line editor would give them), and net.c (the networks in
 * range, the remembered ones, joining).
 *
 * What matters most: a password is asked with nothing shown while typing, is
 * never printed, and is wiped from wifi_ui.c's buffer as soon as it is no
 * longer needed, also when you cancel (and from the key queue, by keys_scrub()); names from strangers' routers (which
 * net.c lets through only without control codes) are shown as text, whatever
 * else is in them, and can't change the rest of the screen.
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"

#define ROWS 24
#define COLS 100

/* ---- Checks ------------------------------------------------------------------ */
static const char *s_test;
static int s_failed;
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    printf("     %s, line %d: %s\n", s_test, line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

/* ---- The password's buffer ---------------------------------------------------- */
// con_ask() remembers where it put a password. From the moment wifi_ui.c no
// longer needs it (net_join() has had it, or you cancelled), the next thing it
// prints must find the buffer wiped: its stack frame is still there then.
static char *s_pass_buf;
static size_t s_pass_cap;
static bool s_expect_wiped;
static int s_wipe_checks;
static void check_wiped(void)
{
    if (!s_expect_wiped) return;
    s_expect_wiped = false;
    s_wipe_checks++;
    for (size_t i = 0; i < s_pass_cap; i++)
        if (s_pass_buf[i]) {
            check("the password was wiped from wifi_ui.c's buffer", false, __LINE__);
            return;
        }
}

// The key queue keeps what was typed until it is written over: after a
// password, keys_scrub() must come before anything else is asked or the screen ends.
static bool s_unscrubbed;
void keys_scrub(void)
{
    s_unscrubbed = false;
}

/* ---- The console ------------------------------------------------------------- */
// As shell.c's: \n becomes \r\n on the way to the terminal.
static char s_printed[1 << 16]; // everything ever printed
void con_printf(const char *fmt, ...)
{
    check_wiped();
    char line[1024], out[2048];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    CHECK(n >= 0 && n < (int)sizeof(line));
    size_t len_out = 0;
    for (const char *p = line; *p; p++) {
        if (*p == '\n') out[len_out++] = '\r';
        out[len_out++] = *p;
    }
    term_write(out, len_out);
    const size_t len = strlen(s_printed);
    snprintf(s_printed + len, sizeof(s_printed) - len, "%s", line);
}

// What the screen shows, line by line.
static char s_screen[ROWS * (4 * COLS + 1) + 1];
static void put_line(const char *line, void *arg)
{
    strcat(s_screen, line);
    strcat(s_screen, "\n");
}
static const char *screen(void)
{
    s_screen[0] = '\0';
    term_dump_text(put_line, NULL);
    return s_screen;
}
static bool on_screen(const char *text)
{
    return strstr(screen(), text) != NULL;
}
// The line of a screen (as screen() gave it) that has this text, or "".
static const char *line_in(const char *s, const char *text)
{
    static char line[4 * COLS + 1];
    const char *at = strstr(s, text);
    line[0] = '\0';
    if (!at) return line;
    while (at > s && at[-1] != '\n')
        at--;
    const char *end = strchr(at, '\n');
    snprintf(line, sizeof(line), "%.*s", (int)(end - at), at);
    return line;
}

// Answers to con_ask(), in order. ok false: Ctrl+C after typing text.
typedef struct {
    const char *text;
    bool ok;
} answer_t;
static const answer_t *s_answers;
static int s_nanswers, s_asked;
static char s_prompts[1024];
static bool s_masks[8];
bool con_ask(const char *prompt, char *out, size_t cap, bool mask)
{
    check("the keys of the last password were scrubbed", !s_unscrubbed, __LINE__);
    con_printf("%s", prompt);
    const size_t len = strlen(s_prompts);
    snprintf(s_prompts + len, sizeof(s_prompts) - len, "%s|", prompt);
    CHECK(s_asked < s_nanswers);
    if (s_asked >= s_nanswers) return false;
    const answer_t *a = &s_answers[s_asked];
    if (s_asked < 8) s_masks[s_asked] = mask;
    s_asked++;
    snprintf(out, cap, "%s", a->text); // as the line editor: what fits
    con_printf(a->ok ? "\n" : "^C\n");
    if (mask) {
        s_pass_buf = out;
        s_pass_cap = cap;
        s_expect_wiped = !a->ok; // cancelled: no longer needed
        s_unscrubbed = true;
    }
    return a->ok;
}
#define ANSWERS(...)                                                \
    do {                                                            \
        static const answer_t answers_[] = {__VA_ARGS__};           \
        s_answers = answers_;                                       \
        s_nanswers = (int)(sizeof(answers_) / sizeof(answers_[0])); \
    } while (0)

/* ---- Keys ---------------------------------------------------------------------- */
// A script; KEY_NONE: half a second passes without a key (then idle() runs).
static const key_event_t *s_keys;
static int s_nkeys, s_next_key;
static void (*s_idle)(void);
bool keys_get(key_event_t *k, uint32_t timeout_ms)
{
    CHECK(s_next_key < s_nkeys); // the script must end with Esc
    if (s_next_key >= s_nkeys) {
        *k = (key_event_t){.code = KEY_ESC};
        return true;
    }
    *k = s_keys[s_next_key++];
    if (k->code != KEY_NONE) return true;
    if (s_idle) s_idle();
    return false;
}
#define K(c)  {.code = (c)}
#define CH(c) {.code = KEY_CHAR, .cp = (c)}
#define WAIT  {.code = KEY_NONE}
// Or built: press() adds a key, so many times.
static key_event_t s_built[128];
static void press(int code, int times)
{
    while (times-- > 0 && s_nkeys < 128)
        s_built[s_nkeys++] = (key_event_t){.code = (uint8_t)code};
    s_keys = s_built;
}
#define KEYS(...)                                          \
    do {                                                   \
        static const key_event_t keys_[] = {__VA_ARGS__};  \
        s_keys = keys_;                                    \
        s_nkeys = (int)(sizeof(keys_) / sizeof(keys_[0])); \
        s_next_key = 0;                                    \
    } while (0)

/* ---- net.c ----------------------------------------------------------------------- */
// The networks in range, strongest first, each with its password ("" open).
typedef struct {
    net_ap_t ap;
    const char *pass;
} air_t;
static air_t s_air[32];
static int s_nair, s_scans;
static bool s_scan_fails;
static char s_saved[NET_MAX_SAVED][33];
static char s_saved_pass[NET_MAX_SAVED][65];
static int s_nsaved;
static net_info_t s_info = {.state = NET_IDLE};
static char s_joins[1024]; // "ssid=pass|" for each net_join(), pass "(saved)" for NULL
static int s_njoins;

static void air(const char *ssid, int rssi, const char *pass)
{
    air_t *a = &s_air[s_nair++];
    *a = (air_t){.ap = {.rssi = rssi, .channel = 6, .open = !pass[0]}, .pass = pass};
    snprintf(a->ap.ssid, sizeof(a->ap.ssid), "%s", ssid);
}
static void remember(const char *ssid, const char *pass)
{
    snprintf(s_saved[s_nsaved], 33, "%s", ssid);
    snprintf(s_saved_pass[s_nsaved++], 65, "%s", pass);
}
static int saved_index(const char *ssid)
{
    for (int i = 0; i < s_nsaved; i++)
        if (!strcmp(s_saved[i], ssid)) return i;
    return -1;
}

int net_scan(net_ap_t *out, int max)
{
    s_scans++;
    if (s_scan_fails) return -1;
    int n = 0;
    for (; n < s_nair && n < max; n++)
        out[n] = s_air[n].ap;
    return n;
}
int net_saved(char out[][33])
{
    for (int i = 0; i < s_nsaved; i++)
        memcpy(out[i], s_saved[i], 33);
    return s_nsaved;
}
bool net_is_saved(const char *ssid)
{
    return saved_index(ssid) >= 0;
}
bool net_saved_with_password(const char *ssid)
{
    const int i = saved_index(ssid);
    return i >= 0 && s_saved_pass[i][0];
}
// The settings memory is full: what changes is not saved, only kept until the
// next start. The real reasons are board.c's.
static bool s_settings_full;
#define NOT_SAVED "Could not save that: the settings memory is full (see troubleshooting)."
const char *setting_not_saved(void)
{
    return NOT_SAVED;
}
bool net_forget(const char *ssid)
{
    const int i = saved_index(ssid);
    if (i < 0) return true;
    s_nsaved--;
    memmove(s_saved[i], s_saved[i + 1], (size_t)(s_nsaved - i) * 33);
    memmove(s_saved_pass[i], s_saved_pass[i + 1], (size_t)(s_nsaved - i) * 65);
    return !s_settings_full;
}
net_info_t net_info(void)
{
    return s_info;
}
const char *net_problem(void)
{
    return "wrong password?";
}
// Works if the password is the network's (in range, or hidden: s_hidden).
static const char *s_hidden_name, *s_hidden_pass;
bool net_join(const char *ssid, const char *pass, bool *remembered)
{
    s_njoins++;
    const size_t len = strlen(s_joins);
    snprintf(s_joins + len, sizeof(s_joins) - len, "%s=%s|", ssid, pass ? pass : "(saved)");
    // From here on it isn't needed
    if (pass && s_pass_buf && pass == s_pass_buf) s_expect_wiped = true;
    const int k = saved_index(ssid);
    const char *use = pass ? pass : k >= 0 ? s_saved_pass[k] : "";
    const char *right = NULL;
    for (int i = 0; i < s_nair; i++)
        if (!strcmp(s_air[i].ap.ssid, ssid)) right = s_air[i].pass;
    if (s_hidden_name && !strcmp(ssid, s_hidden_name)) right = s_hidden_pass;
    if (!right || strcmp(use, right)) {
        s_info = (net_info_t){.state = NET_IDLE};
        return false;
    }
    if (k < 0) remember(ssid, use);
    else if (pass)
        snprintf(s_saved_pass[k], 65, "%s", pass); // as net.c: the one that worked
    if (remembered) *remembered = !s_settings_full;
    s_info = (net_info_t){.state = NET_UP, .ip = "192.0.2.10", .rssi = -55};
    snprintf(s_info.ssid, sizeof(s_info.ssid), "%s", ssid);
    return true;
}

/* ---- Helpers ------------------------------------------------------------------ */
// The usual air: two networks of ours, a café's, and a remembered one far away.
static void neighbourhood(void)
{
    air("Home", -48, "correct horse");
    air("Cafe", -67, "");
    air("Neighbour", -80, "their secret");
    remember("Home", "correct horse");
    remember("Office", "office pass");
}
// The console as it was before: it must come back after the screen.
static void open_screen(void)
{
    con_printf("before the Wi-Fi screen\n");
    wifi_screen();
    CHECK(s_next_key == s_nkeys);
    CHECK(s_asked == s_nanswers);
}
static bool console_back(void)
{
    return on_screen("before the Wi-Fi screen") && !on_screen("Wi-Fi settings");
}
// The last screen the Wi-Fi screen showed, kept before it is left.
static char s_last[sizeof(s_screen)];
static void keep_screen(void)
{
    snprintf(s_last, sizeof(s_last), "%s", screen());
}
// A password must never be printed, not even in part.
static bool printed(const char *text)
{
    return strstr(s_printed, text) || strstr(screen(), text);
}

/* ---- Tests ------------------------------------------------------------------------ */
// The list: in range strongest first, then remembered ones that aren't; the
// one we are on is marked; the first is chosen.
static void t_list(void)
{
    neighbourhood();
    s_info = (net_info_t){.state = NET_UP, .ssid = "Home", .ip = "192.0.2.10", .rssi = -48};
    s_idle = keep_screen;
    KEYS(WAIT, K(KEY_ESC));
    open_screen();
    CHECK(strstr(s_last, "Wi-Fi settings") &&
          strstr(s_last, "Connected to Home   address 192.0.2.10   -48 dBm"));
    const char *home = strstr(s_last, " > ● ▂▄▆█  Home "), *cafe = strstr(s_last, "Cafe"),
               *neighbour = strstr(s_last, "Neighbour"), *office = strstr(s_last, "Office");
    CHECK(home && cafe && neighbour && office && home < cafe && cafe < neighbour &&
          neighbour < office);
    CHECK(strstr(s_last, "password remembered") && strstr(s_last, "Cafe") &&
          strstr(s_last, "remembered, not in range"));
    CHECK(strstr(s_last, "Up/Down choose"));
    char cafe_line[256];
    snprintf(cafe_line, sizeof(cafe_line), "%.*s", (int)(strchr(cafe, '\n') - cafe), cafe);
    CHECK(strstr(cafe_line, "open") && !strstr(cafe_line, "remembered"));
    CHECK(s_scans == 1 && s_njoins == 0);
    CHECK(console_back());
}

// Nothing found, and the scan failed: says so, and q leaves as Esc does.
static void t_nothing(void)
{
    s_scan_fails = true;
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_ENTER), CH('f'), WAIT, CH('Q'));
    open_screen();
    CHECK(strstr(s_last, "Not connected") && strstr(s_last, "No networks found."));
    CHECK(s_njoins == 0 && console_back());
}

// An open network: no password asked.
static void t_join_open(void)
{
    neighbourhood();
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Cafe=|") && s_asked == 0);
    CHECK(strstr(s_last, "Connected to Cafe.") && strstr(s_last, "Connected to Cafe   address"));
    CHECK(!strncmp(line_in(s_last, "open"), " > ● ", 7)); // marked, and still chosen
}

// A network with a password we don't have: asked for, with nothing shown, used
// once, and wiped; never printed.
static void t_join_with_password(void)
{
    neighbourhood();
    ANSWERS({"their secret", true});
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_DOWN), K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(s_masks[0] && strstr(s_prompts, "Password for Neighbour: |") &&
          !strstr(s_prompts, "didn't work"));
    CHECK(!strcmp(s_joins, "Neighbour=their secret|"));
    CHECK(strstr(s_last, "Connected to Neighbour.") && strstr(s_last, "It will be used again"));
    CHECK(s_wipe_checks == 1);
    CHECK(!printed("their") && !printed("secret"));
}

// Joined, but the settings are full: it says so, instead of the promise that
// the network will be used again (after a restart it is gone).
static void t_join_not_saved(void)
{
    neighbourhood();
    ANSWERS({"their secret", true});
    s_settings_full = true;
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_DOWN), K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(strstr(s_last, "Connected to Neighbour.") && strstr(s_last, NOT_SAVED));
    CHECK(!strstr(s_last, "It will be used again"));
}

// A remembered password that no longer works: tried first, then asked for.
static void t_saved_password_changed(void)
{
    air("Home", -48, "new horse");
    remember("Home", "correct horse");
    ANSWERS({"new horse", true});
    s_idle = keep_screen;
    KEYS(K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Home=(saved)|Home=new horse|"));
    CHECK(s_masks[0] && strstr(s_prompts, "That didn't work. Password for Home: |"));
    CHECK(strstr(s_last, "Connected to Home.") && s_wipe_checks == 1);
    CHECK(!printed("horse"));
}

// A remembered network that had a password and now shows as open: anyone
// nearby can put up an open one with its name. After the remembered password
// fails, it asks before joining that, and no keeps the password.
static void t_saved_turned_open(void)
{
    air("Home", -48, ""); // someone else's, with our network's name
    remember("Home", "correct horse");
    ANSWERS({"no", true});
    s_idle = keep_screen;
    KEYS(K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Home=(saved)|") && !s_masks[0]);
    CHECK(strstr(s_prompts, "Connect without a password? (yes/no) |"));
    CHECK(strstr(s_printed, "now shows as open") && strstr(s_last, "Cancelled."));
    CHECK(!strcmp(s_saved_pass[0], "correct horse"));
}
static void t_saved_turned_open_cancelled(void) // Ctrl+C: the same as no
{
    air("Home", -48, "");
    remember("Home", "correct horse");
    ANSWERS({"y", false});
    s_idle = keep_screen;
    KEYS(K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Home=(saved)|") && strstr(s_last, "Cancelled."));
    CHECK(!strcmp(s_saved_pass[0], "correct horse"));
}
// Yes: you know it is open now. It is joined, and remembered as open.
static void t_saved_turned_open_yes(void)
{
    air("Home", -48, "");
    remember("Home", "correct horse");
    ANSWERS({"yes", true});
    s_idle = keep_screen;
    KEYS(K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Home=(saved)|Home=|") && strstr(s_last, "Connected to Home."));
    CHECK(!strcmp(s_saved_pass[0], ""));
}
// Remembered as open, and open: nothing to ask.
static void t_saved_open(void)
{
    air("Cafe", -67, "");
    remember("Cafe", "");
    s_idle = keep_screen;
    KEYS(K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Cafe=(saved)|") && s_asked == 0 &&
          strstr(s_last, "Connected to Cafe."));
}

// A remembered password that works: nothing asked.
static void t_saved_password(void)
{
    neighbourhood();
    s_idle = keep_screen;
    KEYS(K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Home=(saved)|") && s_asked == 0 &&
          strstr(s_last, "Connected to Home."));
}

// A remembered network that is out of range: tried, then asked; it fails.
static void t_wrong_password(void)
{
    neighbourhood();
    ANSWERS({"guess one", true});
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_DOWN), K(KEY_DOWN), K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Office=(saved)|Office=guess one|"));
    CHECK(strstr(s_last, "Could not connect to Office: wrong password?") &&
          strstr(s_last, "Not connected"));
    CHECK(s_wipe_checks == 1 && !printed("guess"));
}

// Ctrl+C in the middle of typing it, or an empty one: nothing joined, and what
// was typed so far is wiped all the same.
static void t_password_cancelled(void)
{
    neighbourhood();
    ANSWERS({"their sec", false}, {"", true});
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_DOWN), K(KEY_ENTER), WAIT, K(KEY_ENTER), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(s_njoins == 0 && strstr(s_last, "Cancelled."));
    CHECK(s_wipe_checks == 1 && !printed("their"));
}

// F forgets a remembered network; on one that isn't, it does nothing.
static void t_forget(void)
{
    neighbourhood();
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), CH('f'), K(KEY_DOWN), K(KEY_DOWN), K(KEY_DOWN), K(KEY_DOWN), CH('F'), WAIT,
         K(KEY_ESC));
    open_screen();
    CHECK(s_nsaved == 1 && !strcmp(s_saved[0], "Home"));
    CHECK(strstr(s_last, "Forgot Office.") && !strstr(s_last, "Office "));
}

// Forgotten, but that could not be saved: it says so instead of "Forgot".
static void t_forget_not_saved(void)
{
    neighbourhood();
    s_settings_full = true;
    s_idle = keep_screen;
    KEYS(CH('f'), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(strstr(s_last, NOT_SAVED) && !strstr(s_last, "Forgot"));
}

// H: a hidden network, by name; an empty password is allowed (an open one).
static void t_hidden(void)
{
    neighbourhood();
    s_hidden_name = "Back Room";
    s_hidden_pass = "";
    ANSWERS({"Back Room", true}, {"", true});
    s_idle = keep_screen;
    KEYS(CH('h'), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!s_masks[0] && s_masks[1]);
    CHECK(strstr(s_prompts,
                 "Name of the hidden network: |  Password for Back Room (empty: none): |"));
    CHECK(!strcmp(s_joins, "Back Room=|") && strstr(s_last, "Connected to Back Room."));
}

// A hidden network we know: its remembered password first.
static void t_hidden_saved(void)
{
    remember("Back Room", "behind the door");
    s_hidden_name = "Back Room";
    s_hidden_pass = "behind the door";
    ANSWERS({"Back Room", true});
    KEYS(CH('H'), K(KEY_ESC));
    open_screen();
    CHECK(!strcmp(s_joins, "Back Room=(saved)|"));
}

// No name, or Ctrl+C: back to the list.
static void t_hidden_cancelled(void)
{
    neighbourhood();
    ANSWERS({"", true}, {"Bac", false});
    s_idle = keep_screen;
    KEYS(CH('h'), CH('h'), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(s_njoins == 0 && strstr(s_last, "Wi-Fi settings") && strstr(s_last, "Home"));
}

// R scans again; the choice stays on the same network, though it moved.
static void t_rescan(void)
{
    neighbourhood();
    s_idle = keep_screen;
    KEYS(K(KEY_DOWN), K(KEY_DOWN), WAIT, CH('r'), WAIT, K(KEY_ESC));
    open_screen();
    CHECK(!strncmp(line_in(s_last, "Neighbour"), " >", 2) && s_scans == 2);
}
static void move_neighbour_up(void)
{
    if (s_scans != 1) {
        keep_screen();
        return;
    }
    s_nair = 0;
    air("Neighbour", -40, "their secret");
    air("Home", -48, "correct horse");
}
static void t_rescan_moves(void)
{
    neighbourhood();
    s_idle = move_neighbour_up;
    KEYS(K(KEY_DOWN), K(KEY_DOWN), WAIT, CH('R'), WAIT, K(KEY_ENTER), WAIT, K(KEY_ESC));
    ANSWERS({"their secret", true});
    open_screen();
    CHECK(s_scans == 3 && !strncmp(s_joins, "Neighbour=", 10)); // the third after joining
}

// Up and Down stop at the ends; a long list scrolls to keep the choice in view.
static void t_long_list(void)
{
    char name[33];
    for (int i = 0; i < 20; i++) {
        snprintf(name, sizeof(name), "Net %02d", i);
        air(name, -40 - i, "x");
    }
    for (int i = 0; i < NET_MAX_SAVED; i++) {
        snprintf(name, sizeof(name), "Far %d", i);
        remember(name, "y");
    }
    s_idle = keep_screen;
    press(KEY_UP, 1); // at the top already
    press(KEY_NONE, 1);
    press(KEY_DOWN, 31); // three more than there are
    press(KEY_NONE, 1);
    press(KEY_UP, 30);
    press(KEY_NONE, 1);
    press(KEY_ESC, 1);
    open_screen();
    // The last screen: back at the top
    CHECK(!strncmp(line_in(s_last, "Net 00"), " >", 2) && !strstr(s_last, "Far 7"));
}
static int s_waits;
static void keep_second(void)
{
    if (++s_waits == 2) keep_screen();
}
static void t_long_list_bottom(void)
{
    char name[33];
    for (int i = 0; i < 20; i++) {
        snprintf(name, sizeof(name), "Net %02d", i);
        air(name, -40 - i, "x");
    }
    for (int i = 0; i < NET_MAX_SAVED; i++) {
        snprintf(name, sizeof(name), "Far %d", i);
        remember(name, "y");
    }
    s_idle = keep_second;
    press(KEY_NONE, 1);
    press(KEY_PGDN, 1); // does nothing here
    press(KEY_DOWN, 30);
    press(KEY_NONE, 1);
    press(KEY_ESC, 1);
    open_screen();
    // 28 lines in all (20 in range and 8 far away), 16 rows for them: the last 16
    CHECK(!strncmp(line_in(s_last, "Far 7"), " >", 2) && !strstr(s_last, "Net 11") &&
          strstr(s_last, "Net 12"));
    CHECK(strstr(s_last, "Up/Down choose"));
}

// No key for half a second: the state is shown again if it changed.
static void comes_up(void)
{
    if (s_info.state == NET_JOINING) {
        s_info = (net_info_t){.state = NET_UP, .ssid = "Home", .ip = "192.0.2.10", .rssi = -48};
        return;
    }
    keep_screen();
}
static void t_state_changes(void)
{
    neighbourhood();
    s_info.state = NET_JOINING;
    s_idle = comes_up;
    KEYS(WAIT, WAIT, K(KEY_ESC));
    open_screen();
    CHECK(strstr(s_last, "Connected to Home"));
}
static void t_joining(void)
{
    neighbourhood();
    s_info.state = NET_JOINING;
    s_idle = keep_screen;
    KEYS(WAIT, K(KEY_ESC));
    open_screen();
    CHECK(strstr(s_last, "Connecting..."));
}

// Names from the air may hold anything but control codes: format directives,
// UTF-8, and bytes that would be control codes on a terminal that isn't in
// UTF-8 mode (C1: 0x9B is CSI, 0x9D OSC), raw or encoded. They are shown as
// text, and the screen around them stays as it is.
static void t_strange_names(void)
{
    air("%s%n%x", -50, "a");
    air("Caf\xc3\xa9 \xe2\x98\x95", -55, "");
    // In octal, so that the digits after them stay digits: \233 is 0x9B, \235 0x9D,
    // \220 0x90 (DCS), \234 0x9C (ST), \302 0xC2 (the first byte of their UTF-8)
    air("x\2332J\23331m", -60, "b");
    air("y\302\2332J\302\2331;1H", -61, "c");
    air("z\302\2350;title", -62, "d");
    air("w\2350;title", -63, "e");
    air("\302\220q\302\234", -64, "f");
    air("0123456789abcdef0123456789ABCDEF", -65, "g"); // 32 bytes, the most there is
    air("Last", -70, "h");
    s_idle = keep_screen;
    KEYS(WAIT, K(KEY_ESC));
    open_screen();
    CHECK(strstr(s_last, "Wi-Fi settings") && strstr(s_last, "Up/Down choose"));
    CHECK(strstr(s_last, "%s%n%x") && strstr(s_last, "Café ☕"));
    CHECK(strstr(s_last, "2J") && strstr(s_last, "0;title") &&
          strstr(s_last, "0123456789abcdef0123456789ABCDEF"));
    CHECK(strstr(s_last, "Last") && strstr(s_last, "Not connected"));
    // Each name on its own line, below the one before: nothing moved the cursor
    const char *at = s_last;
    static const char *const order[] = {"%s%n%x", "Café", "x", "y", "z", "w", "q", "0123", "Last"};
    for (int i = 0; i < 9 && at; i++) {
        at = strchr(at, '\n');
        if (at) at = strstr(at + 1, order[i]);
        check(order[i], at != NULL, __LINE__);
    }
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        if (!term_init(ROWS, COLS)) abort();
        test();
        check("the keys of the last password were scrubbed", !s_unscrubbed, __LINE__);
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s wifi %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_list);
    RUN(t_nothing);
    RUN(t_join_open);
    RUN(t_join_with_password);
    RUN(t_join_not_saved);
    RUN(t_saved_password_changed);
    RUN(t_saved_password);
    RUN(t_saved_turned_open);
    RUN(t_saved_turned_open_cancelled);
    RUN(t_saved_turned_open_yes);
    RUN(t_saved_open);
    RUN(t_wrong_password);
    RUN(t_password_cancelled);
    RUN(t_forget);
    RUN(t_forget_not_saved);
    RUN(t_hidden);
    RUN(t_hidden_saved);
    RUN(t_hidden_cancelled);
    RUN(t_rescan);
    RUN(t_rescan_moves);
    RUN(t_long_list);
    RUN(t_long_list_bottom);
    RUN(t_state_changes);
    RUN(t_joining);
    RUN(t_strange_names);
    printf(failed ? "%d test(s) of wifi_ui.c failed\n" : "wifi_ui.c: all tests passed\n", failed);
    return failed != 0;
}
