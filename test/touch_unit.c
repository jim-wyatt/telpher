/*
 * PC test of main/touch.c, the task that reads the touch panel; run by
 * test/run.sh (unit mode).
 *
 * touch.c is built unchanged, as on the Tab5, with the real gesture.c (what a
 * touch means, also tested in host_test.c): the headers in test/stubs stand in
 * for ESP-IDF, the board support and the touch driver, and this file fakes the
 * panel (a finger on it or not, and reads that fail), the screen (locked or
 * not, turned or not) and the terminal's history.
 *
 * The task runs here as a function: each pause (vTaskDelay) is one round,
 * meanwhile() moves the finger between rounds, and after the rounds a test
 * asked for, a jump (longjmp) ends the task.
 *
 * What matters most: while the lock screen is up, touch does nothing at all,
 * not even reading the panel, and a touch that was going on when it locked
 * doesn't carry on after; touch never makes keys and never counts as somebody
 * being there. That last part needs no test of its own: this file defines no
 * keys_*() and links no keyboard.c, so a touch.c that called one would not
 * build.
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "bsp/touch.h"
#include "esp_log.h"
#include "stubs.h"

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

static char s_log[1024];
static void on_log(const char *tag, const char *line)
{
    snprintf(s_log + strlen(s_log), sizeof(s_log) - strlen(s_log), "%s: %s\n", tag, line);
}

/* ---- The screen and the history ----------------------------------------------- */
static bool s_locked, s_flip;
static int s_offset, s_scroll_calls; // lines scrolled back into the history
static int s_row = -2, s_col = -2;   // the cell given with the last scroll (-1: none)
bool screen_view(bool *flip, int *cell_h)
{
    *flip = s_flip;
    *cell_h = 24;
    return !s_locked;
}
void term_get_size(int *rows, int *cols)
{
    *rows = 29;  // 720 / 24 - 1
    *cols = 106; // 1280 / 12
}
void term_scroll_at(int lines, int row, int col)
{
    s_row = row;
    s_col = col;
    s_scroll_calls++;
    s_offset += lines;
    if (s_offset < 0) s_offset = 0;
    if (s_offset > TERM_SCROLLBACK) s_offset = TERM_SCROLLBACK;
}
void term_scroll(int lines)
{
    term_scroll_at(lines, -1, -1);
}
int term_scroll_offset(void)
{
    return s_offset;
}

/* ---- The panel ------------------------------------------------------------------ */
static struct esp_lcd_touch_s {
    int dummy;
} s_panel;
static esp_err_t s_new_result = ESP_OK;
static bool s_no_handle;
static int s_fingers, s_px, s_py; // the panel's own (portrait) coordinates
static bool s_read_fails, s_get_fails;
static int s_reads;

esp_err_t bsp_touch_new(const bsp_touch_config_t *config, esp_lcd_touch_handle_t *touch)
{
    if (s_new_result == ESP_OK) *touch = s_no_handle ? NULL : &s_panel;
    return s_new_result;
}
esp_err_t esp_lcd_touch_read_data(esp_lcd_touch_handle_t tp)
{
    CHECK(tp == &s_panel);
    s_reads++;
    return s_read_fails ? ESP_FAIL : ESP_OK;
}
esp_err_t esp_lcd_touch_get_data(esp_lcd_touch_handle_t tp, esp_lcd_touch_point_data_t *data,
                                 uint8_t *n, uint8_t max)
{
    CHECK(tp == &s_panel && max >= 1);
    if (s_get_fails) {
        *n = 7; // what a failing driver leaves there must not count
        return ESP_FAIL;
    }
    *n = (uint8_t)(s_fingers < max ? s_fingers : max);
    for (int i = 0; i < *n; i++)
        data[i] = (esp_lcd_touch_point_data_t){.x = s_px + 40 * i, .y = s_py};
    return ESP_OK;
}

/* ---- Running the task ------------------------------------------------------------ */
static jmp_buf s_end;
static int s_rounds, s_stop;
static TickType_t s_last_delay;
static void (*s_meanwhile)(int round);

static void on_delay(TickType_t ticks)
{
    s_last_delay = ticks;
    if (++s_rounds >= s_stop) longjmp(s_end, 1);
    if (s_meanwhile) s_meanwhile(s_rounds);
}
static void on_task_end(void)
{
    longjmp(s_end, 2);
}

// touch_start(), then the task for this many rounds. 2: the task ended itself.
static int run_touch(int rounds)
{
    touch_start();
    CHECK(stub_ntasks == 1 && !strcmp(stub_task_name, "touch") && stub_task_stack == 3072);
    s_rounds = 0;
    s_stop = rounds;
    const int how = setjmp(s_end);
    if (!how) stub_task_fn(NULL);
    return how;
}

/* ---- Tests ------------------------------------------------------------------------ */
static void t_no_panel(void)
{
    s_new_result = ESP_ERR_NOT_FOUND;
    CHECK(run_touch(10) == 2);
    CHECK(strstr(s_log, "No touch panel") && s_reads == 0);
}
static void t_no_handle(void)
{
    s_no_handle = true;
    CHECK(run_touch(10) == 2 && s_reads == 0);
}
static void t_no_memory(void)
{
    stub_task_create_fails = true;
    touch_start();
    CHECK(stub_ntasks == 0 && strstr(s_log, "Not enough memory"));
}

// Nobody touches it: read 20 times a second, nothing scrolls.
static void t_idle(void)
{
    CHECK(run_touch(20) == 1);
    CHECK(s_reads == 20 && s_last_delay == 50 && s_scroll_calls == 0);
}

// A drag down by ten character heights scrolls ten lines back, read 50 times a
// second while the finger is on the glass. Up again by four: four forward.
static int s_from; // where the history was before the drag
static void drag(int round)
{
    if (round == 2) {
        s_fingers = 1;
        s_px = 100;
        s_py = 600;
    }
    if (round > 2 && round <= 12) s_px += 24;
    if (round == 13) CHECK(s_offset == s_from + (s_flip ? -10 : 10) && s_last_delay == 20);
    if (round > 13 && round <= 17) s_px -= 24;
    if (round == 18) s_fingers = 0;
}
static void t_drag(void)
{
    s_meanwhile = drag;
    CHECK(run_touch(20) == 1);
    CHECK(s_offset == 10 - 4 && s_last_delay == 50);
    // It began at portrait (100, 600), landscape (679, 100): row 100 / 24,
    // column 679 * 106 / 1280. A full-screen program that reads the mouse gets
    // the wheel turns there, in the pane under the finger.
    CHECK(s_row == 4 && s_col == 56);
}

// Turned by 180 degrees: the same drag on the glass is the other way round.
static void t_drag_flipped(void)
{
    s_flip = true;
    s_offset = s_from = 60;
    s_meanwhile = drag;
    CHECK(run_touch(20) == 1);
    CHECK(s_offset == 60 - 10 + 4);
    CHECK(s_row == 619 / 24 && s_col == 600 * 106 / 1280); // landscape (600, 619)
}

// A tap while reading the history goes back to the live screen; on the live
// screen it does nothing.
static void taps(int round)
{
    s_fingers = (round >= 3 && round < 6) || (round >= 12 && round < 15);
    s_px = 300;
    s_py = 600;
}
static void t_tap(void)
{
    s_offset = 120;
    s_meanwhile = taps;
    CHECK(run_touch(20) == 1);
    CHECK(s_offset == 0 && s_scroll_calls == 1);
}

// Locked: the panel isn't even read, nothing scrolls, and it looks only five
// times a second. A drag that began before the lock doesn't go on after it: the
// finger's new place is a new touch, not a jump of many lines.
static void lock_mid_drag(int round)
{
    if (round == 2) {
        s_fingers = 1;
        s_px = 100;
        s_py = 600;
    }
    if (round == 4) s_px += 48; // two lines
    if (round == 6) s_locked = true;
    if (round == 7) CHECK(s_last_delay == 200 && s_offset == 2);
    if (round > 6 && round < 20) s_px += 24; // thirteen lines, while locked
    if (round == 20) s_locked = false;
    if (round > 20) s_px += 24;
}
static void t_locked(void)
{
    s_meanwhile = lock_mid_drag;
    CHECK(run_touch(23) == 1);
    CHECK(s_offset == 2 + 2 && s_reads == 6 + 3);
}
static void locked_taps(int round)
{
    s_locked = true;
    s_fingers = round % 4 < 2;
    s_px = 300;
    s_py = 600;
}
static void t_locked_taps(void)
{
    s_offset = 30;
    s_meanwhile = locked_taps;
    CHECK(run_touch(40) == 1);
    // Read once: in the first round, before the lock
    CHECK(s_offset == 30 && s_scroll_calls == 0 && s_reads == 1);
}
static void unlock_with_finger_down(int round)
{
    s_fingers = 1;
    s_px = 100 + 24 * round;
    s_py = 600;
    s_locked = round < 10;
}
static void t_unlocked_with_finger_down(void)
{
    s_locked = true;
    s_meanwhile = unlock_with_finger_down;
    CHECK(run_touch(13) == 1);
    CHECK(s_offset == 2); // rounds 11 and 12; not the lines it moved while locked
}

// A read that fails counts as the finger lifted: the touch ends there (and,
// short and still, it was a tap).
static void failing_reads(int round)
{
    s_fingers = 1;
    s_px = 300;
    s_py = 600;
    s_read_fails = round == 3;
}
static void t_read_fails(void)
{
    s_offset = 5;
    s_meanwhile = failing_reads;
    CHECK(run_touch(6) == 1);
    CHECK(s_offset == 0);
}
static void t_get_fails(void)
{
    s_fingers = 1;
    s_get_fails = true;
    CHECK(run_touch(10) == 1);
    CHECK(s_scroll_calls == 0 && s_last_delay == 50);
}

// A touch that begins on the status bar (the bottom row) or with two fingers
// scrolls nothing.
static void from_status_bar(int round)
{
    s_fingers = 1;
    s_py = 600;
    s_px = 710 - 24 * (round - 1); // begins at landscape y 710: the bottom row
}
static void t_status_bar(void)
{
    s_meanwhile = from_status_bar;
    CHECK(run_touch(10) == 1);
    CHECK(s_scroll_calls == 0);
}
static void two_fingers(int round)
{
    s_fingers = 2;
    s_py = 600;
    s_px = 100 + 24 * round;
}
static void t_two_fingers(void)
{
    s_meanwhile = two_fingers;
    CHECK(run_touch(10) == 1);
    CHECK(s_scroll_calls == 0);
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_delay = on_delay;
        stub_on_task_end = on_task_end;
        stub_on_log = on_log;
        test();
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s touch %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_no_panel);
    RUN(t_no_handle);
    RUN(t_no_memory);
    RUN(t_idle);
    RUN(t_drag);
    RUN(t_drag_flipped);
    RUN(t_tap);
    RUN(t_locked);
    RUN(t_locked_taps);
    RUN(t_unlocked_with_finger_down);
    RUN(t_read_fails);
    RUN(t_get_fails);
    RUN(t_status_bar);
    RUN(t_two_fingers);
    printf(failed ? "%d test(s) of touch.c failed\n" : "touch.c: all tests passed\n", failed);
    return failed != 0;
}
