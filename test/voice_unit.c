/*
 * PC test of main/voice.c, the task that reads the microphone while Ctrl+Space
 * is held; run by test/run.sh (unit mode).
 *
 * voice.c is built unchanged: the headers in test/stubs stand in for ESP-IDF
 * and the sound chip's driver, and this file fakes the chip, the keys and the
 * lock. Every 20 ms piece the chip gives holds its own number (1, 2, 3 ...) in
 * each sample, so a test can see which pieces were kept. before_piece() lets go
 * of the keys, or locks, while a piece is being read.
 *
 * The task runs here as a function; when it would wait for the next press, a
 * jump (longjmp) ends it.
 *
 * What matters most: nothing said after the keys are let go, or after the lock,
 * is kept, also when nobody calls voice_stop(). On the Tab5 the shell's task
 * does that, and it may be waiting for the hub.
 */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "keymap.h"
#include "stubs.h"
#include "talk.h"

static const char *s_test;
static int s_failed;
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    printf("     %s, line %d: %s\n", s_test, line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

#define SKIPPED 15 // 300 ms: the chip's burst
#define FRAMES  320
#define ENDLESS 5000 // pieces, 100 s: it should have stopped long ago

/* ---- The keys, the lock and the settings ---------------------------------------- */
static bool s_held, s_locked;
bool keymap_talk_held(void)
{
    return s_held;
}
bool keys_locked(void)
{
    return s_locked;
}
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    return false;
}

/* ---- The task --------------------------------------------------------------------- */
static TaskFunction_t s_fn;
static void *s_arg;
static int s_notified, s_handle;
static jmp_buf s_end;
static bool s_endless;

BaseType_t xTaskCreateWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                               UBaseType_t priority, TaskHandle_t *handle, uint32_t caps)
{
    s_fn = fn;
    s_arg = arg;
    *handle = (TaskHandle_t)&s_handle;
    return pdPASS;
}
BaseType_t xTaskNotifyGive(TaskHandle_t task)
{
    s_notified++;
    return pdPASS;
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    if (!s_notified) longjmp(s_end, 1);
    s_notified = 0;
    return 1;
}
static void run_task(void)
{
    if (!setjmp(s_end)) s_fn(s_arg);
}

/* ---- The chip --------------------------------------------------------------------- */
static int s_piece;                  // pieces read since the press
static int s_open;                   // what is open: the line, the chip
static bool s_open_fails;            // the chip doesn't answer
static int s_let_go, s_lock, s_stop; // while this piece is read; 0: never
static int s_read_fails;             // reading this one fails
static int s_live_from;              // the first piece read with voice_live()

static void before_piece(int n)
{
    if (voice_live() && !s_live_from) s_live_from = n;
    if (n == s_let_go) s_held = false;
    if (n == s_lock) s_locked = true;
    if (n == s_stop) voice_stop();
}

int esp_codec_dev_read(esp_codec_dev_handle_t dev, void *data, int len)
{
    int16_t *out = data;
    if (++s_piece > ENDLESS) {
        s_endless = true;
        longjmp(s_end, 1);
    }
    before_piece(s_piece);
    if (s_piece == s_read_fails) return -1;
    for (int i = 0; i < len / 2; i++)
        out[i] = (int16_t)s_piece;
    return ESP_CODEC_DEV_OK;
}
int esp_codec_dev_open(esp_codec_dev_handle_t dev, esp_codec_dev_sample_info_t *fs)
{
    CHECK(fs->channel == 2 && fs->bits_per_sample == 16 && fs->sample_rate == 16000);
    return s_open_fails ? -1 : ESP_CODEC_DEV_OK;
}
esp_codec_dev_handle_t esp_codec_dev_new(esp_codec_dev_cfg_t *config)
{
    s_open++;
    return &s_open;
}
void esp_codec_dev_delete(esp_codec_dev_handle_t dev)
{
    s_open--;
}
int esp_codec_dev_close(esp_codec_dev_handle_t dev)
{
    return ESP_CODEC_DEV_OK;
}
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t dev, float db)
{
    return ESP_CODEC_DEV_OK;
}
const audio_codec_data_if_t *audio_codec_new_i2s_data(audio_codec_i2s_cfg_t *config)
{
    s_open++;
    return (const audio_codec_data_if_t *)&s_open;
}
const audio_codec_ctrl_if_t *audio_codec_new_i2c_ctrl(audio_codec_i2c_cfg_t *config)
{
    s_open++;
    return (const audio_codec_ctrl_if_t *)&s_open;
}
const audio_codec_if_t *es7210_codec_new(es7210_codec_cfg_t *config)
{
    s_open++;
    return (const audio_codec_if_t *)&s_open;
}
int audio_codec_delete_codec_if(const audio_codec_if_t *codec)
{
    s_open--;
    return ESP_CODEC_DEV_OK;
}
int audio_codec_delete_ctrl_if(const audio_codec_ctrl_if_t *ctrl)
{
    s_open--;
    return ESP_CODEC_DEV_OK;
}
int audio_codec_delete_data_if(const audio_codec_data_if_t *data)
{
    s_open--;
    return ESP_CODEC_DEV_OK;
}
esp_err_t i2s_new_channel(const i2s_chan_config_t *config, i2s_chan_handle_t *tx,
                          i2s_chan_handle_t *rx)
{
    s_open++;
    *rx = (i2s_chan_handle_t)&s_open;
    return ESP_OK;
}
esp_err_t i2s_channel_init_std_mode(i2s_chan_handle_t handle, const i2s_std_config_t *config)
{
    return ESP_OK;
}
esp_err_t i2s_channel_enable(i2s_chan_handle_t handle)
{
    return ESP_OK;
}
esp_err_t i2s_channel_disable(i2s_chan_handle_t handle)
{
    return ESP_OK;
}
esp_err_t i2s_del_channel(i2s_chan_handle_t handle)
{
    s_open--;
    return ESP_OK;
}
esp_err_t bsp_i2c_init(void)
{
    return ESP_OK;
}
i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return NULL;
}

/* ---- The tests -------------------------------------------------------------------- */
static void reset(const char *test)
{
    s_test = test;
    s_held = true;
    s_locked = s_open_fails = s_endless = false;
    s_piece = s_let_go = s_lock = s_stop = s_read_fails = s_live_from = 0;
}

// Ctrl+Space, until the task waits again. Nobody takes the sound meanwhile, as
// when the shell's task waits for the hub.
static void press(void)
{
    voice_start();
    CHECK(voice_mark() == VOICE_ON);
    run_task();
    CHECK(!s_endless && !voice_live() && s_open == 0);
}

// What is in the ring: whole pieces, from which to which. 0: nothing
static int s_first, s_last;
static void take(void)
{
    int16_t one[FRAMES];
    size_t n;
    s_first = s_last = 0;
    while ((n = voice_take(one, sizeof(one))) > 0) {
        if (!s_first) s_first = one[0];
        s_last = one[n / 2 - 1];
    }
}

static void test_let_go(void)
{
    reset("let go");
    s_let_go = 30;
    press();
    CHECK(s_piece == 30); // the one during which the keys went up is the last read
    CHECK(s_live_from == SKIPPED + 1);
    take();
    CHECK(s_first == SKIPPED + 1 && s_last == 29); // and it isn't kept
    CHECK(voice_mark() == VOICE_OFF);              // nothing went wrong

    reset("let go during the chip's burst");
    s_let_go = 5;
    press();
    CHECK(s_piece == 5 && !s_live_from);
    take();
    CHECK(!s_first);

    reset("let go before the chip is open");
    s_held = false;
    press();
    take();
    CHECK(s_piece == 0 && !s_first);
}

static void test_lock(void)
{
    reset("locked while talking");
    s_lock = 20;
    press();
    take();
    CHECK(s_piece == 20 && s_last == 19);

    reset("locked during the chip's burst");
    s_lock = SKIPPED;
    press();
    take();
    CHECK(s_piece == SKIPPED && !s_first);
}

static void test_others(void)
{
    reset("voice_stop()");
    s_stop = 25;
    press();
    take();
    CHECK(s_piece == 25 && s_last == 24);

    reset("a key stuck down");
    press();
    CHECK(s_piece * 20 >= TALK_MAX_MS && s_piece * 20 <= TALK_MAX_MS + 100);
    take(); // the ring keeps the end: 512 ms
    CHECK(s_last == s_piece && s_last - s_first == 25);

    reset("pressed again");
    s_let_go = 18;
    press();
    reset("pressed again");
    s_let_go = 20;
    press(); // the sound of the first press, which nobody took, is gone
    take();
    CHECK(s_first == SKIPPED + 1 && s_last == 19);

    reset("the chip fails while reading");
    s_read_fails = 20;
    press();
    CHECK(voice_mark() == VOICE_FAILED);

    reset("the chip doesn't start");
    s_open_fails = true;
    press();
    CHECK(s_piece == 0 && voice_mark() == VOICE_FAILED);
}

int main(void)
{
    test_let_go();
    test_lock();
    test_others();
    puts(s_failed ? "voice.c: FAILED" : "voice.c: all passed");
    return s_failed != 0;
}
