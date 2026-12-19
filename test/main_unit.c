/*
 * PC test of main/main.c: what starts, in which order, and what happens when
 * the screen or the console can't start. Run by test/update.sh, which has
 * libsodium.
 *
 * main.c is built unchanged, with the real libsodium. Its two calls into
 * libsodium are wrapped by the linker (--wrap=sodium_init and
 * --wrap=randombytes_set_implementation), so that this file sees them in order
 * with the rest and then passes them on to the real ones. Everything else
 * app_main() starts is a fake that notes it was called.
 *
 * What matters most: libsodium's random source is the chip's (esp_random) and
 * is set before sodium_init(), which already draws random bytes, and before
 * anything that uses libsodium (the vault, the update check, the VPN); a new
 * version on trial that can't show a screen or start the console goes back
 * to the one before.
 *
 * Each test runs in a process of its own (fork): libsodium can be started only
 * once per process.
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "esp_log.h"
#include "esp_random.h"
#include "stubs.h"
#include "update.h"
#include "vpn.h"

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

static char s_log[2048];
static void on_log(const char *tag, const char *line)
{
    snprintf(s_log + strlen(s_log), sizeof(s_log) - strlen(s_log), "%s: %s\n", tag, line);
}

void app_main(void); // ESP-IDF's start-up code calls it; no header declares it

/* ---- What app_main() starts -------------------------------------------------------- */
static char s_calls[256];
static void called(const char *what)
{
    snprintf(s_calls + strlen(s_calls), sizeof(s_calls) - strlen(s_calls), "%s ", what);
}

static bool s_sodium_fails, s_screen_fails, s_trial;
static int s_noise; // bytes asked of the chip's random source

int __real_sodium_init(void);
int __wrap_sodium_init(void)
{
    called("sodium");
    const int r = __real_sodium_init();
    return s_sodium_fails ? -1 : r;
}
int __real_randombytes_set_implementation(const randombytes_implementation *impl);
int __wrap_randombytes_set_implementation(const randombytes_implementation *impl)
{
    called("random");
    return __real_randombytes_set_implementation(impl);
}

// The chip's noise, as a pattern the test can recognise.
void esp_fill_random(void *buf, size_t len)
{
    CHECK(strstr(s_calls, "random") != NULL); // libsodium never draws from anything else
    for (size_t i = 0; i < len; i++)
        ((uint8_t *)buf)[i] = (uint8_t)(0xa5 ^ i);
    s_noise += (int)len;
}
uint32_t esp_random(void)
{
    s_noise += 4;
    return 0x7ab5c0de;
}

void board_init(void)
{
    called("board");
}
void update_start(void)
{
    called("update");
}
bool update_on_trial(void)
{
    return s_trial;
}
bool screen_start(void)
{
    called("screen");
    return !s_screen_fails;
}
void keyboard_start(void)
{
    called("keyboard");
}
void touch_start(void)
{
    called("touch");
}
void net_start(void)
{
    called("net");
}
void vpn_start(void)
{
    called("vpn");
}
void shell_task(void *arg)
{
    called("shell-task");
}
static char s_stacks_when[64];
void board_log_stacks(const char *when)
{
    snprintf(s_stacks_when, sizeof(s_stacks_when), "%s", when);
}

static jmp_buf s_jump;
static void jump(void)
{
    longjmp(s_jump, 1);
}
// app_main() until it returns or restarts the chip: true if it restarted.
static bool start(void)
{
    stub_on_restart = jump;
    if (setjmp(s_jump)) return true;
    app_main();
    return false;
}

/* ---- Tests ----------------------------------------------------------------------- */
static void t_order(void)
{
    CHECK(!start());
    // The random source before libsodium starts, libsodium before the vault,
    // the update check and the VPN; the board first of the rest, because it
    // resets the chip that also powers the Wi-Fi; touch after the screen.
    CHECK(!strcmp(s_calls, "random sodium board update screen keyboard touch net vpn "));
    CHECK(s_log[0] == '\0');
    // The console's task: 80 KB (the SSH key exchange), priority 5, core 0
    // (the drawing task has core 1). Then the one that logs the stacks later.
    CHECK(stub_ntasks == 2);
    CHECK(!strcmp(stub_tasks[0].name, "shell") && stub_tasks[0].fn == shell_task);
    CHECK(stub_tasks[0].stack == 80 * 1024 && stub_tasks[0].priority == 5 &&
          stub_tasks[0].core == 0);
    CHECK(!strcmp(stub_tasks[1].name, "stacks") && stub_tasks[1].priority == 1);
    // libsodium's random numbers are the chip's.
    CHECK(!strcmp(randombytes_implementation_name(), "esp32p4"));
    uint8_t b[16];
    const int before = s_noise;
    randombytes_buf(b, sizeof(b));
    CHECK(s_noise == before + 16 && b[0] == 0xa5 && b[15] == (0xa5 ^ 15));
    CHECK(randombytes_random() == 0x7ab5c0de);
}

// The stack log: a minute later, once, and then the task ends itself.
static void t_stacks_later(void)
{
    start();
    stub_on_task_end = jump;
    const int64_t t0 = stub_now_us;
    if (!setjmp(s_jump)) stub_tasks[1].fn(NULL);
    CHECK(stub_now_us - t0 == 60 * 1000000LL);
    CHECK(!strcmp(s_stacks_when, "60 s after start"));
}

// libsodium that does not start is logged; the rest still starts (the console
// can still say what is wrong).
static void t_sodium_fails(void)
{
    s_sodium_fails = true;
    CHECK(!start());
    CHECK(strstr(s_log, "libsodium did not start") && strstr(s_calls, "vpn "));
}

// No screen: nothing that needs one starts. A new version on trial goes back
// to the one before; the one that is trusted stays (and says why on USB).
static void t_no_screen(void)
{
    s_screen_fails = true;
    CHECK(!start());
    CHECK(!strcmp(s_calls, "random sodium board update screen "));
    CHECK(strstr(s_log, "The display did not start") && stub_ntasks == 0);
}
static void t_no_screen_on_trial(void)
{
    s_screen_fails = true;
    s_trial = true;
    CHECK(start());
    CHECK(!strcmp(s_calls, "random sodium board update screen "));
}

// No memory for the console: the same.
static void t_no_console(void)
{
    stub_task_create_fails = true;
    CHECK(!start());
    CHECK(strstr(s_log, "Not enough memory for the console"));
    CHECK(stub_ntasks == 1 && !strcmp(stub_tasks[0].name, "stacks"));
}
static void t_no_console_on_trial(void)
{
    stub_task_create_fails = true;
    s_trial = true;
    CHECK(start());
    CHECK(stub_ntasks == 0);
}

/* ---- Running the tests -------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_log = on_log;
        test();
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s main %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_order);
    RUN(t_stacks_later);
    RUN(t_sodium_fails);
    RUN(t_no_screen);
    RUN(t_no_screen_on_trial);
    RUN(t_no_console);
    RUN(t_no_console_on_trial);
    printf(failed ? "%d test(s) of main.c failed\n" : "main.c: all tests passed\n", failed);
    return failed != 0;
}
