/*
 * A small SSH server for test/ssh.sh, for what OpenSSH can't do: its prompts are
 * fixed, it needs the real password of a real user, and it never lies.
 *   [SSH_SERVER_ADDR=ADDRESS] ssh_server PORT HOSTKEY MODE [AUTHORIZED_KEY_FILE]
 * Modes:
 *   password   password login
 *   kbd        keyboard-interactive, one hidden prompt (as OpenSSH/PAM would ask)
 *   keypass    key first, then password (AuthenticationMethods publickey,password)
 *   hostile    keyboard-interactive with escape codes in name, instruction and prompts
 *   long       a prompt of 100000 bytes, and one with 256 prompts (libssh 0.11 refuses more and then never answers)
 *   empty      empty name, instruction, prompts, and a round without any prompt
 *   toomany    300 prompts at once: libssh drops them and never answers, the client must give up
 *   forever    asks again and again, never lets you in
 *   silent     never answers a keyboard-interactive login, and stays connected
 *   badsig     would take the key in AUTHORIZED_KEY_FILE, then refuses its signature
 *   flood      password login, then FLOOD_N requests to open forwarded ports with long
 *              addresses, which the client never asked for, before the greeting
 *   burst      password login, then BURST bytes of lines that each ask the terminal
 *              for its state (ESC [5n), the greeting, the end, all at once
 *   stderr     password login, then a line as error output (stderr), the greeting, the end
 * It accepts only the password PASSWORD below, and never prints what it was given.
 * After login it greets, and ends the session.
 *
 * "It never lies" above means: OpenSSH always behaves, and a test of ssh.c
 * also needs a server that doesn't. Everything a server sends is untrusted
 * (CLAUDE.md), so most modes here are a server that is broken or hostile on
 * purpose, and test/ssh.sh checks that the client neither shows its escape
 * codes nor waits for it for ever. Built with libssh's server half, and with
 * AddressSanitizer like the client.
 *
 * Keyboard-interactive is the SSH login where the server sends questions
 * (prompts) with a name and an instruction, and the client shows them and
 * sends the answers. All of that text comes from the server.
 */
#include <libssh/libssh.h>
#include <libssh/server.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PASSWORD "correct-horse-test"
#define FLOOD_N    2000  // of 2 x FLOOD_TEXT bytes: 160 MB that a client must not keep
#define FLOOD_TEXT 40000
#define BURST      40000 // more than one packet (32 KB): the client still has some when the end comes

static const char *s_mode, *s_keyfile;

static const char *const HOSTILE[] = {
    "\x1b[2J\x1b[Hcleared: ",                          // clear the screen
    "\x1b]52;c;aGlqYWNrZWQ=\x07gone: ",                // write the clipboard (OSC 52)
    "\x1b[?1049h\x1b[31mred\x1b[0m: ",                 // other screen, colours
    "c1 raw \x9b" "2J \x9d" "52;c;aGk=\x9c \x90q\x9c: ", // C1 controls as single bytes
    "c1 utf8 \xc2\x9b" "2J \xc2\x9d" "52;c;aGk=\xc2\x9c \xc2\x90q\xc2\x9c: ", // and as UTF-8
    "bell \x07 bs \x08\x08 cr \r lf \n nul-ish \x01\x7f: ",
};
#define N_HOSTILE (int)(sizeof(HOSTILE) / sizeof(*HOSTILE))

static int s_round;

// Channels the client never asked for, as fast as they go: sent without waiting
// for its answers, which libssh takes in later.
static void flood(ssh_session s)
{
    static char text[FLOOD_TEXT + 1];
    memset(text, 'f', FLOOD_TEXT);
    ssh_set_blocking(s, 0);
    for (int i = 0; i < FLOOD_N; i++) {
        ssh_channel c = ssh_channel_new(s);
        if (!c || ssh_channel_open_reverse_forward(c, text, 80, text, 1000 + i) == SSH_ERROR) {
            fprintf(stderr, "flood stopped at %d: %s\n", i, ssh_get_error(s));
            break;
        }
    }
    ssh_set_blocking(s, 1);
}

// Lines that make the client's terminal answer (ESC [5n: "are you all right?"),
// sent at once with the end of the channel behind them, as OpenSSH does. The
// client shows at most 32 KB at a time, so it learns of the end while it still
// has text to show, and the terminal's answers to that text are sent then.
static void burst(ssh_channel ch)
{
    static char text[BURST + 32];
    int n = 0;
    for (int i = 1; n < BURST; i++)
        n += snprintf(text + n, sizeof(text) - n, "line %d\x1b[5n\r\n", i);
    ssh_channel_write(ch, text, n);
}

// Sends this mode's round of keyboard-interactive questions; libssh's result.
static int ask(ssh_message m)
{
    static char big[100001];
    const char *name = "", *instr = "", *prompts[300];
    char echo[300];
    int n = 1;
    if (!strcmp(s_mode, "kbd")) {
        name = "login"; instr = "";
        prompts[0] = "Password: "; echo[0] = 0;
    } else if (!strcmp(s_mode, "hostile")) {
        name = "\x1b[2J\x1b]52;c;bmFtZQ==\x07name";
        instr = "\x1b[2J\x1b[31m\xc2\x9b" "2J instruction\r\nline two";
        for (n = 0; n < N_HOSTILE; n++) { prompts[n] = HOSTILE[n]; echo[n] = n & 1; }
    } else if (!strcmp(s_mode, "long")) {
        memset(big, 'A', sizeof(big) - 1);
        memcpy(big + sizeof(big) - 20, "\x1b[2J end", 9);
        if (s_round % 2 == 0) { n = 1; prompts[0] = big; echo[0] = 0; }
        else for (n = 0; n < 256; n++) { prompts[n] = "q: "; echo[n] = 0; }
    } else if (!strcmp(s_mode, "toomany")) { // one more than libssh takes: it then waits for ever
        for (n = 0; n < 300; n++) { prompts[n] = "q: "; echo[n] = 0; }
    } else if (!strcmp(s_mode, "empty")) {
        if (s_round % 2 == 0) { n = 3; for (int i = 0; i < 3; i++) { prompts[i] = ""; echo[i] = i & 1; } }
        else n = 0;
    } else { // forever
        name = "again"; prompts[0] = "More: "; echo[0] = 0;
    }
    s_round++;
    return ssh_message_auth_interactive_request(m, name, instr, n, prompts, echo);
}

// One connection, from the key exchange to the end. libssh's server API hands
// over each request of the client as a message; every one gets an answer, or
// the client would wait. Logged in ("in"), it opens one session channel and
// answers a shell or command with the greeting.
static void session(ssh_session s)
{
    const int PW = SSH_AUTH_METHOD_PASSWORD, KB = SSH_AUTH_METHOD_INTERACTIVE, PK = SSH_AUTH_METHOD_PUBLICKEY;
    const bool two = !strcmp(s_mode, "keypass"), badsig = !strcmp(s_mode, "badsig");
    const bool by_password = !strcmp(s_mode, "password") || !strcmp(s_mode, "flood") ||
                             !strcmp(s_mode, "burst") || !strcmp(s_mode, "stderr");
    bool key_ok = false, in = false;
    ssh_set_auth_methods(s, two || badsig ? PK : by_password ? PW : KB);
    if (ssh_handle_key_exchange(s) != SSH_OK) return;
    s_round = 0;
    ssh_channel ch = NULL;
    for (ssh_message m; (m = ssh_message_get(s)) != NULL; ssh_message_free(m)) {
        const int type = ssh_message_type(m), sub = ssh_message_subtype(m);
        if (type == SSH_REQUEST_AUTH && !in) {
            if (sub == SSH_AUTH_METHOD_PASSWORD && (by_password || (two && key_ok))) {
                const char *p = ssh_message_auth_password(m);
                if (p && !strcmp(p, PASSWORD)) { ssh_message_auth_reply_success(m, 0); in = true; continue; }
                fprintf(stderr, "wrong password\n");
            } else if (sub == SSH_AUTH_METHOD_PUBLICKEY && (two || badsig) && !key_ok) {
                ssh_key k = ssh_message_auth_pubkey(m), want = NULL;
                if (ssh_pki_import_pubkey_file(s_keyfile, &want) == SSH_OK && ssh_key_cmp(k, want, SSH_KEY_CMP_PUBLIC) == 0) {
                    if (ssh_message_auth_publickey_state(m) == SSH_PUBLICKEY_STATE_NONE) { // only asked
                        ssh_key_free(want); ssh_message_auth_reply_pk_ok_simple(m); continue;
                    }
                    if (badsig) { ssh_key_free(want); ssh_message_reply_default(m); continue; } // as if it were wrong
                    key_ok = true;
                    ssh_set_auth_methods(s, PW);
                    ssh_key_free(want);
                    ssh_message_auth_reply_success(m, 1); // partial: now the password
                    continue;
                }
                ssh_key_free(want);
            } else if (sub == SSH_AUTH_METHOD_INTERACTIVE && !two && !badsig && !by_password) {
                if (!strcmp(s_mode, "silent")) continue; // no answer at all
                if (!ssh_message_auth_kbdint_is_response(m)) { ask(m); continue; }
                const int got = ssh_userauth_kbdint_getnanswers(s);
                if (!strcmp(s_mode, "kbd")) {
                    const char *a = got == 1 ? ssh_userauth_kbdint_getanswer(s, 0) : NULL;
                    if (a && !strcmp(a, PASSWORD)) { ssh_message_auth_reply_success(m, 0); in = true; continue; }
                    fprintf(stderr, "wrong password\n");
                } else if (s_round < 4 || !strcmp(s_mode, "forever")) {
                    ask(m); continue;
                }
                fprintf(stderr, "%d answers, round %d\n", got, s_round);
            }
            ssh_message_reply_default(m); // denied, with the list of what is allowed
        } else if (type == SSH_REQUEST_CHANNEL_OPEN && in && sub == SSH_CHANNEL_SESSION) {
            ch = ssh_message_channel_request_open_reply_accept(m);
        } else if (type == SSH_REQUEST_CHANNEL && in && ch) {
            const int is_run = sub == SSH_CHANNEL_REQUEST_SHELL || sub == SSH_CHANNEL_REQUEST_EXEC;
            if (sub == SSH_CHANNEL_REQUEST_PTY || sub == SSH_CHANNEL_REQUEST_WINDOW_CHANGE || sub == SSH_CHANNEL_REQUEST_ENV || is_run)
                ssh_message_channel_request_reply_success(m);
            else ssh_message_reply_default(m);
            if (is_run) {
                if (!strcmp(s_mode, "flood")) flood(s);
                if (!strcmp(s_mode, "burst")) burst(ch);
                if (!strcmp(s_mode, "stderr")) ssh_channel_write_stderr(ch, "error output\r\n", 14);
                ssh_channel_write(ch, "greeting from the test server\r\n", 31);
                ssh_channel_request_send_exit_status(ch, 0);
                ssh_channel_send_eof(ch);
                ssh_channel_close(ch);
            }
        } else ssh_message_reply_default(m);
    }
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    s_mode = argv[3];
    s_keyfile = argc > 4 ? argv[4] : "";
    signal(SIGPIPE, SIG_IGN);
    ssh_bind b = ssh_bind_new();
    const char *addr = getenv("SSH_SERVER_ADDR"); // to try a real Tab5: an address it can reach
    ssh_bind_options_set(b, SSH_BIND_OPTIONS_BINDADDR, addr ? addr : "127.0.0.1");
    ssh_bind_options_set(b, SSH_BIND_OPTIONS_BINDPORT_STR, argv[1]);
    ssh_bind_options_set(b, SSH_BIND_OPTIONS_HOSTKEY, argv[2]);
    if (ssh_bind_listen(b) != SSH_OK) { fprintf(stderr, "listen: %s\n", ssh_get_error(b)); return 1; }
    for (;;) {
        ssh_session s = ssh_new();
        if (ssh_bind_accept(b, s) == SSH_OK) session(s);
        ssh_disconnect(s);
        ssh_free(s);
    }
}
