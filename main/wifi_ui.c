/*
 * The Wi-Fi settings screen.
 *
 * A full-screen text program, drawn with the same escape codes a program on a
 * server would use, on the terminal's "alternate screen": leaving it brings
 * back what was there before.
 *
 * The `wifi` command in shell.c opens it and it runs in the shell's task: it
 * prints with con_printf() and reads keys with keys_get() like any command.
 * The work (scanning, joining, remembering networks) is done by net.c. In
 * docs/how-it-works.md this is `main/wifi_ui.c`.
 */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "statusbar.h"

#define MAX_ROWS 28
// One line of the list. A remembered network that is not in range has only a name.
typedef struct { net_ap_t ap; bool in_range, saved; } item_t;

static item_t s_items[MAX_ROWS];
static int s_n, s_pick, s_top;            // lines in the list, the chosen one, the first shown

// Network names come from anyone nearby; net_scan() already leaves out names
// with control characters, so they can't send escape sequences to the terminal.
// The choice stays on the same network, if it is still there.
static void collect(void) // networks in range, then remembered ones that aren't
{
    static net_ap_t aps[20];
    static char saved[NET_MAX_SAVED][33];
    char keep[33] = "";
    if (s_pick < s_n) strlcpy(keep, s_items[s_pick].ap.ssid, sizeof(keep));
    const int n = net_scan(aps, 20), ns = net_saved(saved);
    s_n = s_pick = 0;
    for (int i = 0; i < n; i++) s_items[s_n++] = (item_t){.ap = aps[i], .in_range = true};
    for (int k = 0; k < ns; k++) {
        int i = 0;
        while (i < s_n && strcmp(s_items[i].ap.ssid, saved[k])) i++;
        if (i == s_n && s_n < MAX_ROWS) {
            s_items[s_n] = (item_t){0};
            strlcpy(s_items[s_n++].ap.ssid, saved[k], 33);
        }
        if (i < s_n) s_items[i].saved = true;
    }
    for (int i = 0; i < s_n; i++) if (!strcmp(s_items[i].ap.ssid, keep)) s_pick = i;
}

// The whole screen again: title, state, the list (scrolled so that the choice
// is visible), message and help at the bottom. \x1b[H\x1b[2J: cursor home,
// clear the screen; \x1b[K: clear to the end of the line; \x1b[7m: reversed.
static void draw(const char *message)
{
    int rows, cols;
    term_get_size(&rows, &cols);
    const net_info_t net = net_info();
    const int room = rows - 8;
    if (s_pick < s_top) s_top = s_pick;
    if (s_pick >= s_top + room) s_top = s_pick - room + 1;
    con_printf("\x1b[H\x1b[2J\x1b[1;38;2;255;112;67m  Wi-Fi settings" C_0 "\n\n");
    if (net.state == NET_UP) con_printf("  Connected to " C_OK "%s" C_0 "   address %s   %d dBm\n\n", net.ssid, net.ip, net.rssi);
    else con_printf("  %s\n\n", net.state == NET_JOINING ? "Connecting..." : "Not connected");
    for (int i = s_top; i < s_n && i < s_top + room; i++) {
        const item_t *it = &s_items[i];
        const bool here = net.state == NET_UP && !strcmp(it->ap.ssid, net.ssid);
        const char *bars = !it->in_range ? "    " : status_bars_text(it->ap.rssi);
        con_printf("%s %s %s  %-32s  %-9s%s" C_0 "\x1b[K\n", i == s_pick ? "\x1b[7m >" : "  ", here ? "●" : " ", bars, it->ap.ssid,
                   !it->in_range ? "" : it->ap.open ? "open" : "password", it->saved ? it->in_range ? "remembered" : "remembered, not in range" : "");
    }
    if (!s_n) con_printf("  No networks found.\n");
    con_printf("\x1b[%d;1H  %s\n" C_DIM "  Up/Down choose   Enter connect   F forget   H hidden network   R scan again   Esc done" C_0, rows - 1, message);
}

// A plain memset() of a buffer that is not used afterwards may be left out by
// the compiler; through a volatile pointer it can't be.
static void wipe(char *p, size_t n)
{
    for (volatile char *v = p; n-- > 0;)
        *v++ = 0;
}

// Join a network: with the remembered password first, then by asking for one
// (unless the network is open). The password is wiped from the stack at the end.
static void connect_to(const char *ssid, bool open, bool saved, bool hidden)
{
    char pass[65] = "", prompt[110], msg[160];
    int rows, cols;
    term_get_size(&rows, &cols);
    bool ok = false, remembered = true;
    if (saved) { // first with the password we have
        snprintf(msg, sizeof(msg), "Connecting to %s...", ssid);
        draw(msg);
        ok = net_join(ssid, NULL, &remembered);
    }
    // It had a password and now shows as open. Anyone nearby can put up an open
    // network with its name, so that one must not be joined without asking:
    // the password that didn't work would also be replaced with none.
    if (!ok && open && saved && net_saved_with_password(ssid)) {
        char answer[8];
        con_printf("\x1b[%d;1H\x1b[J  " C_ERR "That didn't work, and %s now shows as open." C_0
                   " It had a password: this may be someone else's network with its name.\n",
                   rows - 2, ssid);
        if (!con_ask("  Connect without a password? (yes/no) ", answer, sizeof(answer), false) ||
            (answer[0] | 32) != 'y') {
            draw("Cancelled.");
            return;
        }
    }
    if (!ok && !open) {
        con_printf("\x1b[%d;1H\x1b[J", rows - 1);
        snprintf(prompt, sizeof(prompt), "  %sPassword for %s%s: ", saved ? "That didn't work. " : "", ssid, hidden ? " (empty: none)" : "");
        const bool asked = con_ask(prompt, pass, sizeof(pass), true);
        keys_scrub(); // the key queue keeps what was typed until it is written over
        if (!asked || (!pass[0] && !hidden)) {
            wipe(pass, sizeof(pass)); // Ctrl+C leaves what was typed so far in it
            draw("Cancelled.");
            return;
        }
    }
    if (!ok) {
        snprintf(msg, sizeof(msg), "Connecting to %s...", ssid);
        draw(msg);
        ok = net_join(ssid, pass, &remembered);
    }
    wipe(pass, sizeof(pass));
    if (ok && remembered)
        snprintf(msg, sizeof(msg),
                 C_OK "Connected to %s." C_0 " It will be used again whenever it is in range.",
                 ssid);
    else if (ok)
        snprintf(msg, sizeof(msg), C_OK "Connected to %s." C_0 " " C_ERR "%s" C_0, ssid,
                 setting_not_saved());
    else snprintf(msg, sizeof(msg), C_ERR "Could not connect to %s:" C_0 " %s", ssid, net_problem());
    if (ok) collect();
    draw(msg);
}

// \x1b[?1049h / l: switch to the alternate screen and back. \x1b[?25l / h:
// hide and show the cursor.
void wifi_screen(void)
{
    con_printf("\x1b[?1049h\x1b[?25l");
    s_n = s_pick = s_top = 0;
    draw("Scanning...");
    collect();
    draw("");
    net_state_t shown = net_info().state;
    for (;;) {
        key_event_t k;
        if (!keys_get(&k, 500)) { // no key for half a second: show a change of state
            if (net_info().state != shown) { shown = net_info().state; draw(""); }
            continue;
        }
        const uint32_t c = k.code == KEY_CHAR ? k.cp | 32 : 0; // | 32: 'R' and 'r' alike
        item_t *it = s_n ? &s_items[s_pick] : NULL;
        if (k.code == KEY_ESC || c == 'q') break;
        else if (k.code == KEY_UP && s_pick > 0) s_pick--;
        else if (k.code == KEY_DOWN && s_pick < s_n - 1) s_pick++;
        else if (k.code == KEY_ENTER && it) {
            con_printf("\x1b[?25h");
            connect_to(it->ap.ssid, it->ap.open, it->saved, false);
            shown = net_info().state; // or the result disappears at once
            con_printf("\x1b[?25l");
            continue;
        } else if (c == 'r') {
            draw("Scanning...");
            collect();
        } else if (c == 'f' && it && it->saved) {
            char name[33], msg[120];
            strlcpy(name, it->ap.ssid, sizeof(name));
            if (net_forget(name))
                snprintf(msg, sizeof(msg), "Forgot %s.", name);
            else
                snprintf(msg, sizeof(msg), C_ERR "%s" C_0, setting_not_saved());
            collect();
            draw(msg);
            continue;
        } else if (c == 'h') {
            char name[33];
            int rows, cols;
            term_get_size(&rows, &cols);
            con_printf("\x1b[?25h\x1b[%d;1H\x1b[J", rows - 1);
            if (con_ask("  Name of the hidden network: ", name, sizeof(name), false) && name[0]) {
                con_printf("\x1b[1A");
                connect_to(name, false, net_is_saved(name), true);
                shown = net_info().state;
            } else draw("");
            con_printf("\x1b[?25l");
            continue;
        }
        draw("");
    }
    con_printf("\x1b[?25h\x1b[?1049l");
}
