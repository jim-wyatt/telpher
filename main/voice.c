/*
 * The microphone, for push-to-talk (docs/design-voice.md).
 *
 * The Tab5's two microphones go through an ES7210 audio chip, set up over
 * I2C and read by esp_codec_dev over I2S: a serial line for sound, here two
 * 16-bit channels (left and right: the two microphones) at 16 kHz, with DMA
 * filling memory by itself.
 *
 * A task of its own reads 20 ms at a time while you talk, makes one channel of
 * the two (their average) and keeps it in a ring of half a second, from which
 * ssh.c takes it for the hub. The chip is open only from the press until
 * voice_stop(); otherwise nothing is read. In docs/how-it-works.md this is
 * `main/voice.c`; talk.c decides when, ssh.c sends.
 *
 * The task also looks for itself, before it keeps each piece, whether the keys
 * are still held (allowed()). The shell's task, which would say voice_stop(),
 * may be waiting for the hub just then, and a hub that takes its time must not
 * hear what is said after they were let go.
 *
 * test/voice_unit.c runs this file on the PC, with a chip that isn't one.
 */
#include <string.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "keymap.h"
#include "talk.h"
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

static TaskHandle_t s_task;
// volatile: set by the shell's task, read by this one (and the other way round)
static volatile bool s_want, s_live, s_reading;
static volatile voice_mark_t s_mark;
static volatile int64_t s_mark_until;

// The ring: written by this task, read by ssh.c in the shell's task, on either
// core. The spinlock keeps the two apart. When it is full the oldest sound
// goes: a hub that reads too slowly loses the start, not the end. In PSRAM,
// made at the first press, like the task's buffers: internal RAM is short, and
// the Wi-Fi chip's driver needs a large piece of it at start.
static uint8_t *s_ring;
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

// The chip and its I2S line, set up at each press and taken down after it:
// internal RAM is short (the Wi-Fi chip's driver needs it for every packet),
// and the I2S's DMA buffers must be there. The board package would open the
// speaker's direction too and keep both running for good; here it is only the
// microphones' (RX), with buffers of 4 x 20 ms. The ES7210 is set up as in
// bsp_audio_codec_microphone_init().
typedef struct {
    i2s_chan_handle_t rx;
    const audio_codec_data_if_t *data;
    const audio_codec_ctrl_if_t *ctrl;
    const audio_codec_if_t *codec;
    esp_codec_dev_handle_t dev;
    bool running; // the I2S is enabled, and only this code would disable it
    bool open;    // esp_codec_dev_open() worked: its close also disables the I2S
} mic_t;
static mic_t s_m;

static void close_mic(void)
{
    if (s_m.dev) {
        esp_codec_dev_close(s_m.dev);
        esp_codec_dev_delete(s_m.dev);
    }
    if (s_m.codec) audio_codec_delete_codec_if(s_m.codec);
    if (s_m.ctrl) audio_codec_delete_ctrl_if(s_m.ctrl);
    if (s_m.data) audio_codec_delete_data_if(s_m.data);
    if (s_m.rx) {
        if (s_m.running && !s_m.open) i2s_channel_disable(s_m.rx);
        i2s_del_channel(s_m.rx);
    }
    s_m = (mic_t){0};
}

static bool open_mic(void)
{
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(CONFIG_BSP_I2S_NUM, I2S_ROLE_MASTER);
    chan.dma_desc_num = 4;
    chan.dma_frame_num = FRAMES;
    const i2s_std_config_t cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg =
            I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = BSP_I2S_MCLK,
                     .bclk = BSP_I2S_SCLK,
                     .ws = BSP_I2S_LCLK,
                     .dout = I2S_GPIO_UNUSED,
                     .din = BSP_I2S_DSIN},
    };
    if (bsp_i2c_init() != ESP_OK || i2s_new_channel(&chan, NULL, &s_m.rx) != ESP_OK) goto fail;
    if (i2s_channel_init_std_mode(s_m.rx, &cfg) != ESP_OK || i2s_channel_enable(s_m.rx) != ESP_OK)
        goto fail;
    s_m.running = true;
    audio_codec_i2s_cfg_t i2s = {.port = CONFIG_BSP_I2S_NUM, .rx_handle = s_m.rx};
    s_m.data = audio_codec_new_i2s_data(&i2s);
    audio_codec_i2c_cfg_t i2c = {
        .port = BSP_I2C_NUM, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = bsp_i2c_get_handle()};
    s_m.ctrl = s_m.data ? audio_codec_new_i2c_ctrl(&i2c) : NULL;
    es7210_codec_cfg_t es7210 = {.ctrl_if = s_m.ctrl};
    s_m.codec = s_m.ctrl ? es7210_codec_new(&es7210) : NULL;
    esp_codec_dev_cfg_t dev = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = s_m.codec, .data_if = s_m.data};
    s_m.dev = s_m.codec ? esp_codec_dev_new(&dev) : NULL;
    if (!s_m.dev) goto fail;
    esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 2, .sample_rate = RATE};
    if (esp_codec_dev_open(s_m.dev, &fs) != ESP_CODEC_DEV_OK) goto fail;
    s_m.open = true;
    esp_codec_dev_set_in_gain(s_m.dev, GAIN_DB);
    return true;
fail:
    close_mic();
    return false;
}

// May this piece, read_ms after the press, be kept? Not after voice_stop(), and
// not once the keys are up, the Tab5 is locked or the time is over.
static bool allowed(int read_ms)
{
    if (s_want && (!keymap_talk_held() || keys_locked() || read_ms > TALK_MAX_MS)) s_want = false;
    return s_want;
}

// From the press to voice_stop() (or until allowed() says no): open, drop the
// burst, then read into the ring.
static void voice_task(void *arg)
{
    int16_t *const two = arg, *const one = two + FRAMES * 2;
    const size_t two_size = FRAMES * 2 * sizeof(int16_t), one_size = FRAMES * sizeof(int16_t);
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
        int ms = 0;
        for (; ok && allowed(ms) && ms < SKIP_MS; ms += PIECE_MS)
            ok = esp_codec_dev_read(s_m.dev, two, two_size) == ESP_CODEC_DEV_OK;
        s_live = ok && allowed(ms);
        for (; ok && allowed(ms); ms += PIECE_MS) {
            ok = esp_codec_dev_read(s_m.dev, two, two_size) == ESP_CODEC_DEV_OK;
            for (int i = 0; i < FRAMES; i++)
                one[i] = (int16_t)(((int32_t)two[2 * i] + two[2 * i + 1]) / 2);
            if (ok && allowed(ms)) ring_put((const uint8_t *)one, one_size);
        }
        s_live = false;
        close_mic();
        if (!ok) {
            ESP_LOGW(TAG, "reading the microphone failed");
            s_want = false;
            mark(VOICE_FAILED);
        }
        memset(two, 0, two_size + one_size); // what the room said
        s_reading = false;
    }
}

void voice_start(void)
{
    if (s_want) return;
    if (!s_task) {
        // The ring, then the task's two buffers (both channels, then one)
        uint8_t *mem = heap_caps_calloc(1, RING + FRAMES * 3 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        // Its stack in PSRAM too: the task reads the I2S and talks to the chip
        // over I2C, nothing that needs internal RAM while flash is written.
        if (!mem || xTaskCreateWithCaps(voice_task, "voice", 4096, mem + RING, 6, &s_task,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
            heap_caps_free(mem);
            s_task = NULL;
            mark(VOICE_FAILED);
            return;
        }
        s_ring = mem;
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
