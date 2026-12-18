/*
 * Runs the real main/ssh.c on the PC against a private SSH server
 * (started by test/ssh.sh on 127.0.0.1), with stand-ins for the rest.
 *   ssh_test key                           print the public key line
 *   ssh_test fetch USER PORT MAX - CMD     ssh_fetch(): checksum of what came; stop after MAX bytes
 *   ssh_test run USER PORT ANSWERS KEYS CMD   ANSWERS: for questions, '|' between
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "app.h"

static const char *s_dir, *s_answers = "", *s_keys = "";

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
void setting_purge(const char *ns) {}
void con_printf(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); fflush(stdout); }
bool con_ask(const char *prompt, char *out, size_t cap, bool mask)
{
    size_t n = strcspn(s_answers, "|");
    if (!*s_answers) { printf("%s(no answer)\n", prompt); return false; }
    snprintf(out, cap, "%.*s", (int)n, s_answers);
    s_answers += n + (s_answers[n] == '|');
    printf("%s%s\n", prompt, mask ? "(hidden)" : out);
    return true;
}
void status_left(const char *t) { printf("[status: %s]\n", t); }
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
        *k = c == '\n' ? (key_event_t){.code = KEY_ENTER} : (key_event_t){.code = KEY_CHAR, .cp = c};
        return true;
    }
    if (ms) usleep(ms * 1000);
    return false;
}
static size_t s_got, s_max;
static uint32_t s_sum;
static bool take(void *ctx, const void *d, size_t n)
{
    for (size_t i = 0; i < n; i++) s_sum = s_sum * 31 + ((const uint8_t *)d)[i];
    return (s_got += n) <= s_max;
}
static void put(const char *l, void *a) { if (*l) printf("|%s\n", l); }

int main(int argc, char **argv)
{
    s_dir = getenv("SETTINGS");
    term_init(29, 106);
    if (argc > 1 && !strcmp(argv[1], "key")) { ssh_show_key(); return 0; }
    if (argc < 7) return 2;
    ssh_target_t t = {.port = atoi(argv[3])};
    snprintf(t.user, sizeof(t.user), "%s", argv[2]);
    strcpy(t.host, "127.0.0.1");
    if (!strcmp(argv[1], "fetch")) {
        s_max = atol(argv[4]);
        const bool ok = ssh_fetch(&t, argv[6], take, NULL) == SSH_ENDED;
        printf("[fetch %d, %zu bytes, sum %08x]\n", ok, s_got, s_sum);
        return 0;
    }
    s_answers = argv[4];
    s_keys = argv[5];
    const int r = ssh_run(&t, argv[6][0] ? argv[6] : NULL);
    printf("[result %d]\n", r);
    term_dump_text(put, NULL);
    return 0;
}
