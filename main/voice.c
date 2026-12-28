/*
 * The microphone, for push-to-talk (docs/design-voice.md).
 *
 * The Tab5's two microphones go through an ES7210 audio chip. The board
 * package sets it up (bsp_audio_codec_microphone_init()) and esp_codec_dev
 * reads it, over I2S: a serial line for sound, here two 16-bit channels (left
 * and right: the two microphones) at 16 kHz, with DMA filling memory by itself.
 *
 * A task of its own reads 20 ms at a time while you talk, makes one channel of
 * the two (their average) and keeps it in a ring of half a second, from which
 * ssh.c takes it for the hub. The chip is open only from the press until
 * voice_stop(); otherwise nothing is read. In docs/how-it-works.md this is
 * `main/voice.c`; talk.c decides when, ssh.c sends.
 */
#include <string.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "target.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "voice";

#define RATE     16000
#define GAIN_DB  37.5f // the chip's highest; at 30 dB a voice at typing distance was too quiet
#define PIECE_MS 20
#define FRAMES   (RATE * PIECE_MS / 1000) // 320 a piece
#define SKIP_MS  300                      // the chip starts with a loud burst of about 150 ms
#define RING     16384                    // half a second of mono
#define MARK_US  (3 * 1000000LL)

static esp_codec_dev_handle_t s_mic;
static TaskHandle_t s_task;
// volatile: set by the shell's task, read by this one (and the other way round)
static volatile bool s_want, s_live, s_reading;
static volatile voice_mark_t s_mark;
static volatile int64_t s_mark_until;

// The ring: written by this task, read by ssh.c in the shell's task, on either
// core. The spinlock keeps the two apart. When it is full the oldest sound
// goes: a hub that reads too slowly loses the start, not the end.
static uint8_t s_ring[RING];
static size_t s_start, s_used;
static portMUX_TYPE s_ring_lock = portMUX_INITIALIZER_UNLOCKED;

static void ring_put(const uint8_t *p, size_t n)
{
    taskENTER_CRITICAL(&s_ring_lock);
    for (size_t i = 0; i < n; i++) {
        if (s_used == RING) {
            s_start = (s_start + 1) % RING;
            s_used--;
        }
        s_ring[(s_start + s_used++) % RING] = p[i];
    }
    taskEXIT_CRITICAL(&s_ring_lock);
}

size_t voice_take(void *buf, size_t cap)
{
    uint8_t *out = buf;
    taskENTER_CRITICAL(&s_ring_lock);
    size_t n = s_used < cap ? s_used : cap;
    n &= ~(size_t)1; // whole samples only
    for (size_t i = 0; i < n; i++)
        out[i] = s_ring[(s_start + i) % RING];
    s_start = (s_start + n) % RING;
    s_used -= n;
    taskEXIT_CRITICAL(&s_ring_lock);
    return n;
}

static void mark(voice_mark_t m)
{
    s_mark = m;
    s_mark_until = esp_timer_get_time() + MARK_US;
}

// The board package sets the I2S up for one channel at 48 kHz unless it is
// given a config first: this one is both channels at 16 kHz. Once; it stays.
static bool chip(void)
{
    if (s_mic) return true;
    const i2s_std_config_t cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg =
            I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = BSP_I2S_MCLK,
                     .bclk = BSP_I2S_SCLK,
                     .ws = BSP_I2S_LCLK,
                     .dout = BSP_I2S_DOUT,
                     .din = BSP_I2S_DSIN},
    };
    if (bsp_audio_init(&cfg) != ESP_OK) return false;
    s_mic = bsp_audio_codec_microphone_init();
    return s_mic != NULL;
}

static bool open_mic(void)
{
    if (!chip()) return false;
    esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 2, .sample_rate = RATE};
    if (esp_codec_dev_open(s_mic, &fs) != ESP_CODEC_DEV_OK) return false;
    esp_codec_dev_set_in_gain(s_mic, GAIN_DB);
    return true;
}

// From the press to voice_stop(): open, drop the burst, then read into the ring.
static void voice_task(void *arg)
{
    static int16_t two[FRAMES * 2], one[FRAMES];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!s_want) continue;
        s_reading = true;
        if (!open_mic()) {
            ESP_LOGW(TAG, "the microphone chip did not start");
            s_want = false;
            s_reading = false;
            mark(VOICE_FAILED);
            continue;
        }
        bool ok = true;
        for (int ms = 0; ok && s_want && ms < SKIP_MS; ms += PIECE_MS)
            ok = esp_codec_dev_read(s_mic, two, sizeof(two)) == ESP_CODEC_DEV_OK;
        s_live = ok && s_want;
        while (ok && s_want) {
            ok = esp_codec_dev_read(s_mic, two, sizeof(two)) == ESP_CODEC_DEV_OK;
            for (int i = 0; i < FRAMES; i++)
                one[i] = (int16_t)(((int32_t)two[2 * i] + two[2 * i + 1]) / 2);
            if (ok) ring_put((const uint8_t *)one, sizeof(one));
        }
        s_live = false;
        esp_codec_dev_close(s_mic);
        if (!ok) {
            ESP_LOGW(TAG, "reading the microphone failed");
            s_want = false;
            mark(VOICE_FAILED);
        }
        memset(two, 0, sizeof(two)); // what the room said
        memset(one, 0, sizeof(one));
        s_reading = false;
    }
}

void voice_start(void)
{
    if (s_want) return;
    if (!s_task && xTaskCreate(voice_task, "voice", 4096, NULL, 6, &s_task) != pdPASS) {
        s_task = NULL;
        mark(VOICE_FAILED);
        return;
    }
    taskENTER_CRITICAL(&s_ring_lock);
    s_start = s_used = 0;
    taskEXIT_CRITICAL(&s_ring_lock);
    s_mark_until = 0;
    s_want = true;
    xTaskNotifyGive(s_task);
}

void voice_stop(void)
{
    s_want = false;
}

bool voice_live(void)
{
    return s_live;
}

void voice_refused(void)
{
    s_want = false;
    mark(VOICE_REFUSED);
}

voice_mark_t voice_mark(void)
{
    if (s_want || s_reading) return VOICE_ON; // the microphone is open
    return esp_timer_get_time() < s_mark_until ? s_mark : VOICE_OFF;
}

// The setting holds a saved host's name; `voice NAME` made sure it has a user.
// Read here without the shell's parse_target(), which may ask or explain.
bool voice_host_is(const ssh_target_t *t)
{
    char name[16], saved[110], user[TARGET_USER_MAX + 1], host[TARGET_HOST_MAX + 1];
    int port;
    if (!setting_get(MY_SETTINGS, "voice", name, sizeof(name))) return false;
    if (!setting_get("hosts", name, saved, sizeof(saved))) return false;
    if (target_split(saved, user, host, &port) != TARGET_OK || !user[0]) return false;
    return !strcmp(user, t->user) && !strcmp(host, t->host) && port == t->port;
}
