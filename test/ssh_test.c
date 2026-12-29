/*
 * Runs the real main/ssh.c on the PC against a private SSH server
 * (started by test/ssh.sh on 127.0.0.1), with stand-ins for the rest.
 *   ssh_test key                           print the public key line
 *   ssh_test pin HOST PORT TYPE KEY        ssh_pin_host(); unpin HOST PORT: ssh_unpin_host()
 *   ssh_test forget HOST PORT              ssh_forget_host()
 *   ssh_test known                         ssh_list_known(), then the screen
 *   ssh_test fetch USER PORT MAX KEYS CMD  ssh_fetch(): checksum of what came; stop after MAX bytes;
 *                                          KEYS as below, or - for none
 *   ssh_test run USER PORT ANSWERS KEYS CMD   ANSWERS: for questions, '|' between;
 *                                             a leading '*': that one answer to any number of questions
 * Environment: SSHLOG=1 lets libssh log everything it does (to stderr).
 * After a run it prints how much memory it needed at most.
 *
 * On the Tab5, ssh.c is surrounded by the console, the keyboard and the
 * settings store (NVS, in flash). Here each of those is a stand-in written
 * below, with the names that main/app.h declares: settings are small files in
 * the folder $SETTINGS, questions are answered from ANSWERS, and keys come
 * from KEYS. main/ssh.c, main/term.c and main/vault.c are the real files.
 *
 * KEYS, one character at a time, 40 ms apart: '~' waits 2 s, '^' and a letter
 * is Ctrl+letter, '%' is a font change (a new terminal size), '!' is the
 * disconnect key, a newline is Enter, '&' is Alt+k. '@' presses Ctrl+Space on
 * the Tab5's keyboard and holds it (keymap_talk_held()) until '#' lets go; '<'
 * does the same with the space bar first (a plain space, then Ctrl). '>' locks
 * the Tab5, for the rest of the run.
 * Everything else is typed as it is.
 *
 * Push-to-talk: with VOICE set, every session goes to the voice host. The
 * microphone is a stand-in that, 300 ms after voice_start(), gives 32 bytes a
 * millisecond, the letters A to Z over and over; "[voice start]",
 * "[voice stop]" and "[voice refused]" say what ssh.c asked of it.
 *
 * What test/ssh.sh looks for in the output: "[result N" is the ssh_result_t
 * that ssh_run() returned (0 ended, 1 lost, 2 refused, 3 failed,
 * 4 unreachable, 5 signature refused, in the order of app.h), and lines that
 * start with '|' are the terminal's text afterwards, as the screen showed it.
 */
#include <dirent.h>
#include <errno.h>
#include <sys/resource.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libssh/libssh.h>

#include "app.h"

static const char *s_dir, *s_answers = "", *s_keys = "";

/* ---- Stand-ins for board.c: settings as files ---------------------------- */
static void path(char *out, const char *ns, const char *key) { sprintf(out, "%s/%s.%s", s_dir, ns, key); }
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    char p[300]; path(p, ns, key);
    FILE *f = fopen(p, "r");
    out[0] = 0;
    if (!f) return false;
    size_t n = fread(out, 1, cap - 1, f);
    out[n] = 0;
    fclose(f);
    return true;
}
bool setting_set(const char *ns, const char *key, const char *v)
{
    char p[300]; path(p, ns, key);
    if (!v) { unlink(p); return true; }
    FILE *f = fopen(p, "w"); fputs(v, f); fclose(f); return true;
}
bool setting_exists(const char *ns, const char *key) { char p[300]; path(p, ns, key); return access(p, F_OK) == 0; }
void setting_purge(const char *ns) {}
// Every file NS.KEY. The real one leaves out values of 160 characters or more;
// this one passes up to 4095 on, so that ssh.c's own limits are tested too.
void setting_each(const char *ns, void (*fn)(const char *key, const char *value))
{
    DIR *d = opendir(s_dir);
    const size_t n = strlen(ns);
    for (struct dirent *e; d && (e = readdir(d));) {
        char v[4096];
        if (strncmp(e->d_name, ns, n) || e->d_name[n] != '.') continue;
        if (setting_get(ns, e->d_name + n + 1, v, sizeof(v))) fn(e->d_name + n + 1, v);
    }
    if (d) closedir(d);
}
// What the real console does with text: it goes into the terminal, which is what the screen dump shows.
static void to_screen(const char *s)
{
    for (const char *p = s; *p; p++) {
        if (*p == '\n') term_write("\r", 1);
        term_write(p, 1);
    }
}
static void half_typed_check(void);
void con_printf(const char *fmt, ...)
{
    half_typed_check(); // before anything is written to this frame
    char buf[4096];
    va_list a; va_start(a, fmt); vsnprintf(buf, sizeof(buf), fmt, a); va_end(a);
    fputs(buf, stdout); fflush(stdout);
    to_screen(buf);
}
void con_not_saved(void)
{
    con_printf("Could not save that.\n");
}
// Anything in a prompt that would start an escape sequence or move the cursor. C1 controls
// (raw or as UTF-8) are not counted: the terminal runs in UTF-8 mode, where it ignores them;
// the screen dump of the test shows that it really does.
/* ---- Stand-ins for shell.c and screen.c ---------------------------------- */
static bool has_control(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return true;
    return false;
}
// The real con_ask() edits OUT in place, so on Ctrl+C a half-typed password is
// still in the caller's buffer. The stand-in leaves one there too, and the next
// con_printf() ("Not logged in.") looks whether the caller wiped it. By then the
// caller has returned: its buffer is stack nobody uses yet, and only the top of
// con_printf()'s own frame lies over it, so most of the text would still be there.
#define HALF_TYPED "half-typed-secret-"
static const char *s_half;
static size_t s_half_cap;
__attribute__((no_sanitize_address, noinline)) static void half_typed_check(void)
{
    const size_t m = strlen(HALF_TYPED);
    size_t run = 0;
    // A plain loop: the sanitizer would refuse a library call that reads another frame
    for (size_t i = 0; s_half && i < s_half_cap; i++) {
        run = ((const volatile char *)s_half)[i] == HALF_TYPED[(i % m)] ? run + 1 : 0;
        if (run == 2 * m) {
            printf("[HALF-TYPED SECRET LEFT IN MEMORY]\n");
            break;
        }
    }
    s_half = NULL;
}
// The key queue keeps what was typed until it is written over: after a hidden
// answer, keys_scrub() must come before the next question or the end.
static bool s_unscrubbed;
void keys_scrub(void)
{
    s_unscrubbed = false;
}
static void scrubbed_check(void)
{
    if (s_unscrubbed) printf("[TYPED SECRET LEFT IN THE KEY QUEUE]\n");
    s_unscrubbed = false;
}
static int s_asked;
bool con_ask(const char *prompt, char *out, size_t cap, bool mask)
{
    scrubbed_check();
    s_unscrubbed = mask;
    const bool always = *s_answers == '*';
    const size_t n = strcspn(s_answers + always, "|");
    s_asked++;
    if (has_control(prompt)) printf("[CONTROL IN PROMPT]\n");
    if (!*s_answers) {
        if (mask) {
            for (size_t i = 0; i + 1 < cap; i++)
                out[i] = HALF_TYPED[i % strlen(HALF_TYPED)];
            out[cap - 1] = 0;
            s_half = out, s_half_cap = cap;
        }
        printf("%s(no answer)\n", prompt);
        to_screen(prompt);
        to_screen("^C\n");
        return false;
    }
    snprintf(out, cap, "%.*s", (int)n, s_answers + always);
    if (!always) s_answers += n + (s_answers[n] == '|');
    printf("%s%s\n", prompt, mask ? "(hidden)" : out);
    to_screen(prompt);
    to_screen("\n");
    return true;
}
void status_left(const char *t) { printf("[status: %s]\n", t); }

/* ---- Stand-ins for voice.c and keymap.c (push-to-talk, see above) -------- */
static bool s_talk_held, s_voice_on, s_locked;
static int64_t s_voice_since;
static size_t s_voice_given;
static int64_t ms_now(void)
{
    struct timespec n;
    clock_gettime(CLOCK_MONOTONIC, &n);
    return n.tv_sec * 1000LL + n.tv_nsec / 1000000;
}
bool keymap_talk_held(void)
{
    return s_talk_held;
}
bool keys_locked(void)
{
    return s_locked;
}
bool voice_host_is(const ssh_target_t *t)
{
    return getenv("VOICE") != NULL;
}
void voice_start(void)
{
    if (s_voice_on) return;
    s_voice_on = true;
    s_voice_since = ms_now();
    s_voice_given = 0;
    printf("[voice start]\n");
}
void voice_stop(void)
{
    if (s_voice_on) printf("[voice stop]\n");
    s_voice_on = false;
}
bool voice_live(void)
{
    return s_voice_on && ms_now() - s_voice_since >= 300;
}
size_t voice_take(void *buf, size_t cap)
{
    if (!voice_live()) return 0;
    const size_t due = (size_t)(ms_now() - s_voice_since - 300) * 32;
    size_t n = due - s_voice_given < cap ? due - s_voice_given : cap;
    for (size_t i = 0; i < n; i++)
        ((char *)buf)[i] = (char)('A' + (s_voice_given + i) % 26);
    s_voice_given += n;
    return n;
}
void voice_refused(void)
{
    s_voice_on = false;
    printf("[voice refused]\n");
}
voice_mark_t voice_mark(void)
{
    return s_voice_on ? VOICE_ON : VOICE_OFF;
}
// Stand-in for keyboard.c: the next key from KEYS when it is due (see above).
bool keys_get(key_event_t *k, uint32_t ms)
{
    static struct timespec next;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (*s_keys && (now.tv_sec > next.tv_sec || (now.tv_sec == next.tv_sec && now.tv_nsec >= next.tv_nsec))) {
        next = now;
        next.tv_nsec += 40000000;
        if (next.tv_nsec >= 1000000000) { next.tv_sec++; next.tv_nsec -= 1000000000; }
        const char c = *s_keys++;
        if (c == '~') { next.tv_sec += 2; return false; }               // a pause
        if (c == '^') { *k = (key_event_t){.code = KEY_CHAR, .cp = *s_keys++, .mods = MOD_CTRL}; return true; }
        if (c == '%') { term_resize(22, 80); return false; }            // the user changes the font size
        if (c == '!') { *k = (key_event_t){.code = KEY_DISCONNECT}; return true; }
        if (c == '&') {
            *k = (key_event_t){.code = KEY_CHAR, .cp = 'k', .mods = MOD_ALT};
            return true;
        }
        if (c == '@') {
            s_talk_held = true;
            *k = (key_event_t){.code = KEY_CHAR, .cp = ' ', .mods = MOD_CTRL};
            return !s_locked; // locked: the key goes to the lock screen
        }
        if (c == '>') { // the lock screen comes, as engage_lock() does it
            s_locked = true;
            voice_stop();
            return false;
        }
        if (c == '<') { // the space bar first, then Ctrl: a plain space, then held
            s_talk_held = true;
            *k = (key_event_t){.code = KEY_CHAR, .cp = ' '};
            return true;
        }
        if (c == '#') {
            s_talk_held = false;
            return false;
        }
        *k = c == '\n' ? (key_event_t){.code = KEY_ENTER} : (key_event_t){.code = KEY_CHAR, .cp = c};
        return true;
    }
    if (ms) usleep(ms * 1000);
    return false;
}
static size_t s_got, s_max;
static uint32_t s_sum;
// ssh_fetch() hands over the data here. It only keeps a checksum (the same
// as test/ssh.sh computes in Python) and says stop once MAX bytes came.
static bool take(void *ctx, const void *d, size_t n)
{
    for (size_t i = 0; i < n; i++) s_sum = s_sum * 31 + ((const uint8_t *)d)[i];
    return (s_got += n) <= s_max;
}
static void put(const char *l, void *a) { if (*l) printf("|%s\n", l); }

// Files open now: a socket left open by a session shows here.
static int open_files(void)
{
    int n = 0;
    DIR *d = opendir("/proc/self/fd");
    while (d && readdir(d)) n++;
    if (d) closedir(d);
    return n;
}
// ssh.c's own close() calls come here (test/ssh.sh links with --wrap=close).
// Closing a socket that is closed already is a bug even when nothing happens
// here: on the Tab5 another task may have opened a socket with that number in
// the meantime, and that one would be closed.
int __real_close(int fd);
int __wrap_close(int fd)
{
    const int r = __real_close(fd);
    if (r != 0 && errno == EBADF) printf("[CLOSED TWICE: socket %d]\n", fd);
    return r;
}

static void leaks(int before)
{
    const int now = open_files();
    if (now > before) printf("[LEAK: %d more open files]\n", now - before);
}

int main(int argc, char **argv)
{
    s_dir = getenv("SETTINGS");
    term_init(29, 106);
    if (argc > 1 && !strcmp(argv[1], "key")) { ssh_show_key(); return 0; }
    if (argc == 6 && !strcmp(argv[1], "pin")) return !ssh_pin_host(argv[2], atoi(argv[3]), argv[4], argv[5]);
    // What they found: ssh_removal_t in main/app.h
    if (argc == 4 && !strcmp(argv[1], "unpin")) {
        printf("[removal %d]\n", ssh_unpin_host(argv[2], atoi(argv[3])));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "known")) {
        ssh_list_known();
        term_dump_text(put, NULL);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "forget")) {
        printf("[removal %d]\n", ssh_forget_host(argv[2], atoi(argv[3])));
        return 0;
    }
    if (argc < 7) return 2;
    ssh_target_t t = {.port = atoi(argv[3])};
    snprintf(t.user, sizeof(t.user), "%s", argv[2]);
    strcpy(t.host, "127.0.0.1");
    if (!strcmp(argv[1], "fetch")) {
        s_max = atol(argv[4]);
        if (strcmp(argv[5], "-")) s_keys = argv[5];
        const int files = open_files();
        const ssh_result_t r = ssh_fetch(&t, argv[6], take, NULL);
        leaks(files);
        printf("[fetch %d, %zu bytes, sum %08x]\n[result %d]\n", r == SSH_ENDED, s_got, s_sum, r);
        // Steps that got somewhere, for update.c's trial
        printf("[progress %u]\n", (unsigned)ssh_progress());
        return 0;
    }
    if (getenv("SSHLOG")) ssh_set_log_level(SSH_LOG_TRACE);
    s_answers = argv[4];
    s_keys = argv[5];
    const int files = open_files();
    const int r = ssh_run(&t, argv[6][0] ? argv[6] : NULL);
    scrubbed_check();
    leaks(files);
    struct rusage use;
    getrusage(RUSAGE_SELF, &use); // the most memory it ever had, in KB on Linux
    printf("[result %d, asked %d, peak memory %ld MB]\n", r, s_asked, use.ru_maxrss / 1024);
    term_dump_text(put, NULL);
    return 0;
}
