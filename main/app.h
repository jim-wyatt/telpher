/*
 * What the modules of Telpher offer each other.
 *
 *   term.c / render.c / keymap.c   portable core (also tested on the PC)
 *   screen.c     panel, drawing task, status bar
 *   keyboard.c   Tab5 Keyboard (I2C) and typing over USB serial -> key queue
 *   touch.c      the touch panel: scrolling through the history (gesture.c decides, also tested on the PC)
 *   net.c        Wi-Fi through the ESP32-C6, time from the internet
 *   clock_rule.c which time from the internet the clock may take (also tested on the PC)
 *   wifi_ui.c    Wi-Fi settings screen
 *   board.c      battery, clock, charger, saved settings (NVS)
 *   shell.c      the console: line editor and commands
 *   ping.c       the ping command
 *   ssh.c        the SSH client
 *   vault.c      the private keys, behind a passphrase if you set one
 *   vpn.c        the WireGuard tunnel
 *   update.c     new versions of this app, over SSH
 *
 * The files that use ESP-IDF include this header, so it is the map of who
 * calls whom. The plain C files that are also built on the PC for the tests
 * (term.c, render.c, keymap.c, clock_rule.c, statusbar.c, gesture.c, manifest.c) don't:
 * each has a small header of its own. So do vault.c, ping.c, vpn.c and update.c.
 * docs/how-it-works.md has the same list with more words, and the reasons.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "clock_rule.h"
#include "term.h"

/* ---- keyboard.c --------------------------------------------------------- */
void keyboard_start(void);                // the tasks for the keyboard and for USB typing
bool keyboard_present(void);              // the Tab5 Keyboard answers now
// Next key, waiting up to timeout_ms; false: none came. Scrolling, font size and
// brightness keys are handled inside and never returned.
bool keys_get(key_event_t *k, uint32_t timeout_ms);
uint32_t keys_idle_ms(void);              // since the last key, from the keyboard or over USB
// The lock screen: while on, keys go only to keys_get_locked(), never to the
// console or a session, and the USB screen dump stays silent.
void keys_lock(bool on);
// The lock screen is up. The keymap still follows the keys then, so
// keymap_talk_held() alone is no leave to open the microphone.
bool keys_locked(void);
bool keys_get_locked(key_event_t *k, uint32_t timeout_ms);
void keys_scrub(void);                    // write over keys that were typed (a passphrase)
// Typing over USB (and the screen dump). Off: a computer on the cable can't type.
bool keys_usb_on(void);
// Also remembered. False: not saved, so it holds only until the next start.
bool keys_usb(bool on);

/* ---- screen.c ----------------------------------------------------------- */
bool screen_start(void);                  // false: the display could not be started
// -1 / +1; false at the end of the list. saved (or NULL): whether it is remembered
bool screen_font_step(int step, bool *saved);
bool screen_flip(void);                   // turn the picture by 180 degrees. False: not saved
int screen_brightness(int delta);         // returns the new value in percent
void status_left(const char *text);       // left side of the status bar
const char *screen_font_name(void);       // "small", "medium" or "large"
// Hide the console behind these lines of text (separated by \n), centred. NULL:
// show it again. A session goes on running underneath; the picture is not drawn.
void screen_cover(const char *text);
// What touch.c needs to turn a finger's position into lines: whether the
// picture is turned, and the height of a character in pixels. false: the lock
// screen covers the console, and touch must do nothing.
bool screen_view(bool *flip, int *cell_h);
void screen_status_text(char *out, size_t n); // the status bar, each piece in [ ], for the screen dump

/* ---- touch.c ------------------------------------------------------------ */
void touch_start(void);                   // drag to scroll the history, tap to go back; never sends anything

/* ---- net.c -------------------------------------------------------------- */
// The Wi-Fi radio is a second chip, the ESP32-C6; net.c hides that. Names have
// room for 32 bytes, the most Wi-Fi allows, and the address for "255.255.255.255".
typedef enum { NET_OFF, NET_STARTING, NET_IDLE, NET_JOINING, NET_UP, NET_FAILED } net_state_t;
typedef struct {
    net_state_t state;
    char ssid[33], ip[16];
    int rssi;                             // signal strength in dBm: -50 strong, -80 weak
} net_info_t;
typedef struct { char ssid[33]; int rssi, channel; bool open, wifi6; } net_ap_t;

void net_start(void);                     // starts the radio; joining goes on in a task
net_info_t net_info(void);                // a copy of the state now
bool net_wait_up(uint32_t timeout_ms);    // false: no Wi-Fi in that time, or none to wait for
int net_scan(net_ap_t *out, int max);     // how many found; blocks about 3 s; -1 on error
// Blocks; remembers the network if it works. pass NULL: the remembered one.
// remembered (or NULL): false when that could not be saved.
bool net_join(const char *ssid, const char *pass, bool *remembered);
const char *net_problem(void);            // why joining failed, in words
#define NET_MAX_SAVED 8
int net_saved(char out[][33]);            // names of remembered networks, newest first; how many
bool net_is_saved(const char *ssid);
bool net_saved_with_password(const char *ssid); // remembered, and not as an open network
bool net_forget(const char *ssid); // false: could not be saved
// A network time that was not used because it is too far from the clock,
// moved on to now (seconds since 1970). False: there is none.
bool net_time_refused(int64_t *net);
bool net_time_take(void);                 // you said yes: the clock takes it
// Once each: why the network's time was not used, with that time and the
// clock's then. CLOCK_TAKE: nothing to tell.
clock_verdict_t net_time_news(int64_t *net, int64_t *then);

/* ---- wifi_ui.c ---------------------------------------------------------- */
void wifi_screen(void);                   // full-screen settings; returns when left

/* ---- board.c ------------------------------------------------------------ */
void board_init(void);                    // first thing at start: settings, clock, charger
bool board_settings_were_reset(void);     // NVS had to be erased at this start
void board_log_stacks(const char *when);  // log each task's unused stack
typedef struct { bool valid, charging, usb; float volts, amps; int percent; } battery_t;
battery_t board_battery(void);            // valid false: no battery, or it could not be read
void board_clock_from_network(void);      // after SNTP: also set the RTC
// POSIX TZ string, e.g. "UTC0"; also saved. False: not saved, so it holds only
// until the next start.
bool board_set_tz(const char *tz);

// Settings in NVS (ESP-IDF's key-value store in flash, kept over restarts and power
// cuts). ns is the group ("namespace"), key the name: 15 characters at most each.
// Values are strings; get returns false (and "") if not set.
// Telpher's own settings. The group has the project's first name: a Tab5 that
// is updated must find its settings where they were.
#define MY_SETTINGS "cyberdeck"
bool setting_get(const char *ns, const char *key, char *out, size_t cap);
bool setting_set(const char *ns, const char *key, const char *value); // NULL: erase. False: not saved
// Why the last setting_set() that failed did, as a sentence for the console
// ("Could not save that: ..."). con_not_saved() prints it.
const char *setting_not_saved(void);
// Is there such a setting, even one that setting_get() can't read (too long,
// another type, flash trouble)? False only when it is certainly not there.
bool setting_exists(const char *ns, const char *key);
// Numbers, in MY_SETTINGS only. get: fallback if not set.
int setting_get_int(const char *key, int fallback);
bool setting_set_int(const char *key, int value);
void setting_purge(const char *ns);        // overwrite what was erased there before: it stays readable otherwise
// Erases every setting in ns and overwrites them in the flash. False: not all gone.
bool setting_clear(const char *ns);
// How much of the settings memory is used, in entries of 32 bytes. A value
// takes one entry, and one more for each 32 bytes of it. False: no reading.
bool setting_room(int *used, int *total);
// Calls fn for each string setting in ns (those up to 159 characters).
void setting_each(const char *ns, void (*fn)(const char *key, const char *value));

/* ---- shell.c ------------------------------------------------------------ */
void shell_task(void *arg);               // the console's task (made in main.c); never returns
bool shell_running(void);                 // the console has started
// Make sure the keys can be used, asking for the passphrase if there is one.
// For what decides whom to trust (updates, host keys). false: not unlocked.
bool shell_unlock(void);
// printf() to the screen, from the shell's task only. The attribute lets the
// compiler check the arguments against the format, as for printf().
void con_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void con_not_saved(void); // setting_not_saved(), as an error
// Ask for a line. mask: show nothing while typing. false: Ctrl+C / Ctrl+D,
// or questions are off.
bool con_ask(const char *prompt, char *out, size_t cap, bool mask);
void con_questions(bool on);              // off: con_ask() says no at once, for checks that nobody watches

/* ---- ssh.c -------------------------------------------------------------- */
typedef struct {
    char user[33], host[65];
    int port;
    char label[106]; // user@name as the user typed it (a saved host's name, not its address); "": user@host
} ssh_target_t;
// Connect, log in and run until the session ends. command NULL: login shell.
typedef enum {
    SSH_ENDED,       // finished, or you left
    SSH_LOST,        // an SSH server answered, then it broke off or failed (also its key exchange): try again later
    SSH_REFUSED,     // trying again makes no sense
    SSH_FAILED,      // what ran there broke off or ended with an error, e.g. tmux when its server was restarted
    SSH_UNREACHABLE, // no SSH server answered at all (name, network, firewall): try again later
    SSH_SIGNATURE_REFUSED, // the server, whose key was checked, takes this board's key but refuses its
                           // signature: our fault, not the network's (see update.c)
} ssh_result_t;
ssh_result_t ssh_run(const ssh_target_t *t, const char *command);
// Run a command there without a terminal and hand over what it prints, piece by
// piece. SSH_ENDED: all of it; SSH_FAILED: the command failed, take() said no
// or Ctrl+C was pressed; SSH_LOST: the connection broke off or fell silent.
ssh_result_t ssh_fetch(const ssh_target_t *t, const char *command, bool (*take)(void *ctx, const void *data, size_t n), void *ctx);
// Moves on with each step of a connection or login, and each read (see update.c)
uint32_t ssh_progress(void);
void ssh_show_key(void);                  // this board's public key (made the first time)
void ssh_new_key(void);                   // replace it with a new one, and show that
// What removing a server's known or pinned key did. Each server's is saved under
// a short hash of its name, so another server's can be in the place of this one's.
typedef enum {
    SSH_REMOVED,        // it is gone
    SSH_NONE_SAVED,     // there was none of this server's
    SSH_OTHERS_IN_SLOT, // another server's is in its place and stays; ssh.c said whose
    SSH_REMOVE_FAILED,  // the settings could not be written
} ssh_removal_t;
// The next connection asks about its key again
ssh_removal_t ssh_forget_host(const char *host, int port);
bool ssh_pin_host(const char *host, int port, const char *type, const char *key); // only this key from now on
ssh_removal_t ssh_unpin_host(const char *host, int port);
bool ssh_pinned(const char *host, int port); // true: a key is pinned, only that one is taken
void ssh_list_known(void);                   // `host known`: the saved server keys and pins

/* ---- voice.c: the microphone, for push-to-talk (docs/design-voice.md) ---- */
typedef enum { VOICE_OFF, VOICE_ON, VOICE_REFUSED, VOICE_FAILED } voice_mark_t;
void voice_start(void); // open it; the first 300 ms are dropped, then voice_live()
void voice_stop(void);  // close it (also the lock, shell.c)
bool voice_live(void);  // its sound is coming
size_t voice_take(void *buf, size_t cap); // that sound, s16le mono 16 kHz, oldest first; bytes
void voice_refused(void);                 // the hub refused `voice`: stop, and say so for a while
voice_mark_t voice_mark(void);            // for the status bar: on, or why it stopped, for 3 s
bool voice_host_is(
    const ssh_target_t *t); // the host of the `voice` setting: push-to-talk goes there

// "[user@]host[:port]" or a saved name, and its network is up. Explains if not.
bool shell_target(const char *arg, ssh_target_t *t);
bool shell_parse_target(const char *arg, ssh_target_t *t); // the same without the network

// Colours for con_printf(): ANSI escape sequences that the terminal (term.c)
// understands. C_0 goes back to normal.
#define C_DIM "\x1b[2m"
#define C_ERR "\x1b[91m"
#define C_OK  "\x1b[92m"
#define C_HI  "\x1b[96m"
#define C_0   "\x1b[0m"
