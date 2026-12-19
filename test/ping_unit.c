/*
 * PC test of main/ping.c, the `ping` command; run by test/run.sh (unit mode).
 *
 * ping.c is built unchanged, as on the Tab5: the headers in test/stubs stand in
 * for ESP-IDF's esp_ping, lwIP and FreeRTOS, and this file fakes esp_ping (and
 * with it the network), name lookups and the console. esp_ping sends from a
 * task of its own and calls back for each answer; here the callbacks come
 * while ping_run() waits for its queue (stub_on_wait), one per wait, as they
 * would from that task. A test may also make them all come at once.
 *
 * What matters most: ping_run() always ends, also when esp_ping falls silent or
 * sends more than the queue holds, and leaves nothing behind (the session, the
 * queue, the name lookup's answer), except the queue when esp_ping's task may
 * still use it.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netdb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "ping.h"
#include "ping/ping_sock.h"
#include "stubs.h"

#define SEC 1000000LL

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

/* ---- The console ------------------------------------------------------------ */
static char s_out[4096];
void con_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const size_t len = strlen(s_out);
    vsnprintf(s_out + len, sizeof(s_out) - len, fmt, ap);
    va_end(ap);
}

/* ---- Names: host.example is 192.0.2.7; addresses are themselves ---------------- */
static int s_open_answers;
int getaddrinfo(const char *host, const char *service, const struct addrinfo *hints,
                struct addrinfo **res)
{
    CHECK(!service && hints && hints->ai_family == AF_INET);
    struct in_addr in;
    if (!strcmp(host, "host.example"))
        inet_pton(AF_INET, "192.0.2.7", &in);
    else if (inet_pton(AF_INET, host, &in) != 1)
        return EAI_NONAME;
    struct addrinfo *a = calloc(1, sizeof(*a) + sizeof(struct sockaddr_in));
    struct sockaddr_in *sin = (struct sockaddr_in *)(a + 1);
    sin->sin_family = AF_INET;
    sin->sin_addr = in;
    a->ai_family = AF_INET;
    a->ai_addr = (struct sockaddr *)sin;
    a->ai_addrlen = sizeof(*sin);
    *res = a;
    s_open_answers++;
    return 0;
}
void freeaddrinfo(struct addrinfo *res)
{
    s_open_answers--;
    free(res);
}

/* ---- esp_ping ----------------------------------------------------------------- */
// What esp_ping's task reports, in order: 1 an answer after ms, 0 a timeout,
// -1 the end of the session.
typedef struct {
    int kind;
    uint32_t ms;
} event_t;
static const event_t *s_events;
static int s_nevents, s_next, s_quiet_from = -1; // from this event on, only after ping_run()
static bool s_all_at_once, s_new_fails;
static esp_ping_config_t s_cfg;
static esp_ping_callbacks_t s_cbs;
static int s_sessions, s_starts, s_deletes, s_dropped;
static uint32_t s_gap; // what esp_ping_get_profile() tells now
static int SESSION = 1;

static void deliver_one(void)
{
    const event_t *e = &s_events[s_next++];
    QueueHandle_t q = s_cbs.cb_args;
    const UBaseType_t before = uxQueueMessagesWaiting(q);
    s_gap = e->ms;
    if (e->kind > 0)
        s_cbs.on_ping_success(&SESSION, q);
    else if (!e->kind)
        s_cbs.on_ping_timeout(&SESSION, q);
    else
        s_cbs.on_ping_end(&SESSION, q);
    s_dropped += uxQueueMessagesWaiting(q) == before;
}
static bool ping_task(void)
{
    if (!s_starts || s_next == s_nevents || s_next == s_quiet_from) return false; // fallen silent
    deliver_one();
    return true;
}

esp_err_t esp_ping_new_session(const esp_ping_config_t *config, const esp_ping_callbacks_t *cbs,
                               esp_ping_handle_t *hdl_out)
{
    if (s_new_fails) return ESP_ERR_NO_MEM;
    s_sessions++;
    s_cfg = *config;
    s_cbs = *cbs;
    CHECK(cbs->on_ping_success && cbs->on_ping_timeout && cbs->on_ping_end && cbs->cb_args);
    *hdl_out = &SESSION;
    return ESP_OK;
}
esp_err_t esp_ping_start(esp_ping_handle_t hdl)
{
    CHECK(hdl == &SESSION && s_sessions == 1);
    s_starts++;
    while (s_all_at_once && s_next < s_nevents)
        deliver_one();
    return ESP_OK;
}
esp_err_t esp_ping_delete_session(esp_ping_handle_t hdl)
{
    CHECK(hdl == &SESSION);
    s_deletes++;
    return ESP_OK;
}
esp_err_t esp_ping_get_profile(esp_ping_handle_t hdl, esp_ping_profile_t profile, void *data,
                               uint32_t size)
{
    CHECK(hdl == &SESSION && profile == ESP_PING_PROF_TIMEGAP && size == sizeof(uint32_t));
    memcpy(data, &s_gap, sizeof(s_gap));
    return ESP_OK;
}

#define EVENTS(...)                                              \
    do {                                                         \
        static const event_t events_[] = {__VA_ARGS__};          \
        s_events = events_;                                      \
        s_nevents = (int)(sizeof(events_) / sizeof(events_[0])); \
    } while (0)

// After every ping: the session and the queue are gone, and so is the lookup's answer.
static void cleaned_up(int line)
{
    check("the session was deleted", s_deletes == s_sessions, line);
    check("the lookup's answer was freed", s_open_answers == 0, line);
    check("the queue was deleted", !stub_queues[0], line);
}

/* ---- Tests -------------------------------------------------------------------- */
static void t_four_answers(void)
{
    EVENTS({1, 12}, {1, 9}, {1, 250}, {1, 0}, {-1, 0});
    ping_run("host.example");
    CHECK(s_cfg.count == 4);
    struct in_addr want;
    inet_pton(AF_INET, "192.0.2.7", &want);
    CHECK(s_cfg.target_addr.addr == want.s_addr);
    CHECK(!strcmp(s_out, "answer from 192.0.2.7 in 12 ms\nanswer from 192.0.2.7 in 9 ms\n"
                         "answer from 192.0.2.7 in 250 ms\nanswer from 192.0.2.7 in 0 ms\n"));
    cleaned_up(__LINE__);
}

static void t_timeouts(void)
{
    EVENTS({0, 0}, {1, 30}, {0, 0}, {0, 0}, {-1, 0});
    ping_run("198.51.100.1");
    CHECK(!strcmp(s_out, "no answer\nanswer from 198.51.100.1 in 30 ms\nno answer\nno answer\n"));
    cleaned_up(__LINE__);
}

static void t_name_not_found(void)
{
    ping_run("nowhere.example");
    CHECK(!strcmp(s_out, "nowhere.example: name not found\n"));
    CHECK(s_sessions == 0);
    cleaned_up(__LINE__);
}

// esp_ping says nothing more after two answers: ten seconds later, it stops.
// Its task was only held up, though: later it sends the rest, and the end, into
// the queue, which must still be there.
static void t_falls_silent(void)
{
    EVENTS({1, 5}, {1, 6}, {0, 0}, {1, 7}, {-1, 0});
    s_quiet_from = 2;
    const int64_t before = stub_now_us;
    ping_run("host.example");
    CHECK(!strcmp(s_out, "answer from 192.0.2.7 in 5 ms\nanswer from 192.0.2.7 in 6 ms\n"));
    CHECK(stub_now_us - before >= 10 * SEC && stub_now_us - before < 11 * SEC);
    CHECK(s_deletes == 1 && s_open_answers == 0);
    // The task sends the rest. AddressSanitizer stops here if the queue was freed.
    while (s_next < s_nevents)
        deliver_one();
    CHECK(stub_queues[0] && uxQueueMessagesWaiting(stub_queues[0]) == 3);
    CHECK(!strcmp(s_out, "answer from 192.0.2.7 in 5 ms\nanswer from 192.0.2.7 in 6 ms\n"));
}

// More at once than the queue holds (8): the rest is dropped, esp_ping's task
// doesn't wait for room, and ping_run() still ends. The end was dropped too, so
// for all ping_run() knows, the task may still use the queue: it stays.
static void t_more_than_fits(void)
{
    EVENTS({1, 1}, {1, 2}, {1, 3}, {1, 4}, {1, 5}, {1, 6}, {1, 7}, {1, 8}, {1, 9}, {1, 10},
           {-1, 0});
    s_all_at_once = true;
    ping_run("host.example");
    int lines = 0;
    for (const char *p = s_out; (p = strchr(p, '\n')); p++)
        lines++;
    CHECK(lines == 8 && strstr(s_out, "in 8 ms\n") && !strstr(s_out, "in 9 ms"));
    CHECK(s_dropped == 3);
    CHECK(s_deletes == 1 && s_open_answers == 0 && stub_queues[0]);
}

static void t_session_fails(void)
{
    s_new_fails = true;
    ping_run("host.example");
    CHECK(!strcmp(s_out, "") && s_starts == 0);
    cleaned_up(__LINE__);
}

static void t_no_queue(void)
{
    stub_queue_create_fails = true;
    ping_run("host.example");
    CHECK(!strcmp(s_out, "") && s_sessions == 0);
    cleaned_up(__LINE__);
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_wait = ping_task;
        test();
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s ping %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_four_answers);
    RUN(t_timeouts);
    RUN(t_name_not_found);
    RUN(t_falls_silent);
    RUN(t_more_than_fits);
    RUN(t_session_fails);
    RUN(t_no_queue);
    printf(failed ? "%d test(s) of ping.c failed\n" : "ping.c: all tests passed\n", failed);
    return failed != 0;
}
