/*
 * PC test of main/board.c: the settings in flash (NVS), the clock chip, the
 * charger, the battery and the stack log. Run by test/run.sh (unit mode).
 *
 * board.c is built unchanged, as on the Tab5: the headers in test/stubs stand
 * in for ESP-IDF, the board support and the two chip drivers, and this file
 * fakes the calls behind them. NVS is a small model of ESP-IDF's: namespaces and
 * keys of up to 15 characters, strings with their NUL, a size limit, handles
 * that are read-only or not, entries in the order NVS keeps them (a new value
 * goes to the end), and what an erase leaves behind in the flash unless the
 * handle purges. Any of its calls can be made to fail with the codes the real
 * one returns.
 *
 * What matters most, because the vault, the SSH pins and the Wi-Fi rely on it:
 * setting_get() refuses a value too long for the buffer rather than cutting it,
 * and never leaves part of one in it; setting_exists() says "yes" when the
 * flash is in trouble, never "no" (a "no" would let the vault think a key was
 * never there); a value that could not be saved keeps the old one, whole;
 * overwritten and erased values don't stay readable in the flash; every handle
 * and iterator is given back, also after a failure; a full or newer NVS is
 * erased once at start, and the console is told; and no value ever reaches the
 * log, only its name.
 *
 * Each test runs in a process of its own (fork): board.c keeps its state in
 * static variables that only a restart of the Tab5 would clear.
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "esp_log.h"
#include "ina226.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "rx8130.h"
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

/* ---- The log ----------------------------------------------------------------- */
static char s_log[1 << 14];
static size_t s_log_len;
static int s_log_lines;
static size_t s_longest_line;
static void on_log(const char *tag, const char *line)
{
    const int n = snprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, "%s: %s\n", tag, line);
    if (n > 0 && (size_t)n < sizeof(s_log) - s_log_len) s_log_len += (size_t)n;
    if (strlen(line) > s_longest_line) s_longest_line = strlen(line);
    s_log_lines++;
}
static bool logged(const char *text)
{
    return strstr(s_log, text) != NULL;
}
static void forget_log(void)
{
    s_log[0] = '\0';
    s_log_len = 0;
    s_log_lines = 0;
    s_longest_line = 0;
}

/* ---- NVS ------------------------------------------------------------------------ */
#define NVS_ROOM      4000 // bytes of values the fake has room for
#define NVS_MAX_VALUE 4000 // ESP-IDF's longest string, with its NUL
#define MAX_ENTRIES   64
#define MAX_HANDLES   8
#define MAX_LEFT      64

static struct entry {
    char ns[16], key[16];
    nvs_type_t type;
    char *value;  // with its NUL
    size_t size;  // strlen + 1
    bool damaged; // the value's checksum is wrong
} s_nvs[MAX_ENTRIES];
static int s_nentries;
static char s_namespaces[16][16];
static int s_nnamespaces;
static bool s_nvs_up; // nvs_flash_init() succeeded

// What an erase or an overwrite without purging leaves behind: still in the
// flash, readable by anyone who reads the chip.
static struct {
    char ns[16];
    char *value;
} s_left[MAX_LEFT];
static int s_nleft;

static struct {
    bool open;
    char ns[16];
    nvs_open_mode_t mode;
} s_handles[MAX_HANDLES + 1]; // handle 0 is never given out
static int s_opens, s_commits, s_live_iterators;

// Each is returned instead of doing the call, for as long as it is set.
static struct {
    esp_err_t open, open_rw, get, set, erase, commit, purge, find, next, stats;
    int next_after; // next: only after this many entries went well
} s_fail;

// nvs_flash_init()'s answers, one per call; after the last, ESP_OK.
static esp_err_t s_init_results[4];
static int s_ninit_results, s_inits, s_erases;
static esp_err_t s_erase_result;

static size_t nvs_used(void)
{
    size_t n = 0;
    for (int i = 0; i < s_nentries; i++)
        n += s_nvs[i].size;
    return n;
}
static bool ns_known(const char *ns)
{
    for (int i = 0; i < s_nnamespaces; i++)
        if (!strcmp(s_namespaces[i], ns)) return true;
    return false;
}
static int find_entry(const char *ns, const char *key)
{
    for (int i = 0; i < s_nentries; i++)
        if (!strcmp(s_nvs[i].ns, ns) && !strcmp(s_nvs[i].key, key)) return i;
    return -1;
}
static void leave_behind(const char *ns, const char *value)
{
    if (s_nleft == MAX_LEFT) abort();
    snprintf(s_left[s_nleft].ns, sizeof(s_left[0].ns), "%s", ns);
    s_left[s_nleft++].value = strdup(value);
}
static void drop_entry(int i, bool purge)
{
    if (!purge) leave_behind(s_nvs[i].ns, s_nvs[i].value);
    free(s_nvs[i].value);
    memmove(&s_nvs[i], &s_nvs[i + 1], (size_t)(s_nentries - i - 1) * sizeof(s_nvs[0]));
    s_nentries--;
}
// A value as the test puts it there, as an older firmware or another program would.
static void put(const char *ns, const char *key, const char *value, nvs_type_t type)
{
    if (!ns_known(ns)) snprintf(s_namespaces[s_nnamespaces++], 16, "%s", ns);
    const int old = find_entry(ns, key);
    if (old >= 0) drop_entry(old, true);
    struct entry *e = &s_nvs[s_nentries++];
    *e = (struct entry){.type = type, .value = strdup(value), .size = strlen(value) + 1};
    snprintf(e->ns, sizeof(e->ns), "%s", ns);
    snprintf(e->key, sizeof(e->key), "%s", key);
}
static const char *value_of(const char *ns, const char *key)
{
    const int i = find_entry(ns, key);
    return i < 0 ? NULL : s_nvs[i].value;
}
// Anywhere in the flash: a value, or what an erase left.
static bool in_flash(const char *text)
{
    for (int i = 0; i < s_nentries; i++)
        if (strstr(s_nvs[i].value, text)) return true;
    for (int i = 0; i < s_nleft; i++)
        if (strstr(s_left[i].value, text)) return true;
    return false;
}
static int open_handles(void)
{
    int n = 0;
    for (int i = 1; i <= MAX_HANDLES; i++)
        n += s_handles[i].open;
    return n;
}

static bool name_ok(const char *name, esp_err_t *err)
{
    if (!name || !name[0])
        *err = ESP_ERR_NVS_INVALID_NAME;
    else if (strlen(name) > NVS_KEY_NAME_MAX_SIZE - 1)
        *err = ESP_ERR_NVS_KEY_TOO_LONG;
    else
        return true;
    return false;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
    s_opens++;
    esp_err_t err;
    if (!s_nvs_up) return ESP_ERR_NVS_NOT_INITIALIZED;
    if (s_fail.open) return s_fail.open;
    if (mode != NVS_READONLY && s_fail.open_rw) return s_fail.open_rw;
    if (!name_ok(ns, &err)) return err;
    if (!ns_known(ns)) {
        if (mode == NVS_READONLY) return ESP_ERR_NVS_NOT_FOUND;
        snprintf(s_namespaces[s_nnamespaces++], 16, "%s", ns);
    }
    for (nvs_handle_t h = 1; h <= MAX_HANDLES; h++) {
        if (s_handles[h].open) continue;
        s_handles[h].open = true;
        s_handles[h].mode = mode;
        snprintf(s_handles[h].ns, sizeof(s_handles[h].ns), "%s", ns);
        *out = h;
        return ESP_OK;
    }
    CHECK(!"more handles open at once than board.c ever needs");
    return ESP_ERR_NO_MEM;
}
void nvs_close(nvs_handle_t h)
{
    CHECK(h >= 1 && h <= MAX_HANDLES && s_handles[h].open);
    if (h >= 1 && h <= MAX_HANDLES) s_handles[h].open = false;
}
static bool handle_ok(nvs_handle_t h)
{
    const bool ok = h >= 1 && h <= MAX_HANDLES && s_handles[h].open;
    CHECK(ok);
    return ok;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *length)
{
    esp_err_t err;
    if (!handle_ok(h)) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!name_ok(key, &err)) return err;
    if (s_fail.get) return s_fail.get;
    const int i = find_entry(s_handles[h].ns, key);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    struct entry *e = &s_nvs[i];
    if (e->type != NVS_TYPE_STR) return ESP_ERR_NVS_TYPE_MISMATCH;
    if (!length) return ESP_ERR_NVS_INVALID_LENGTH;
    if (!out) { // the size is in the entry's header, which has a checksum of its own
        *length = e->size;
        return ESP_OK;
    }
    if (*length < e->size) {
        *length = e->size;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    *length = e->size;
    memcpy(out, e->value, e->size);
    if (e->damaged) {
        // As ESP-IDF does: the value is read first, then its checksum is found
        // wrong, the entry is erased, and the answer is "not found".
        out[0] ^= 0x55;
        drop_entry(i, true);
        return ESP_ERR_NVS_NOT_FOUND;
    }
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value)
{
    esp_err_t err;
    if (!handle_ok(h)) return ESP_ERR_NVS_INVALID_HANDLE;
    if (s_handles[h].mode == NVS_READONLY) return ESP_ERR_NVS_READ_ONLY;
    if (!name_ok(key, &err)) return err;
    if (s_fail.set) return s_fail.set;
    const size_t size = strlen(value) + 1;
    if (size > NVS_MAX_VALUE) return ESP_ERR_NVS_VALUE_TOO_LONG;
    const int old = find_entry(s_handles[h].ns, key);
    // NVS writes the new value before it erases the old one: when there is no
    // room for both, the old one stays as it was.
    if (nvs_used() + size > NVS_ROOM) return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    if (old >= 0) drop_entry(old, s_handles[h].mode == NVS_READWRITE_PURGE);
    struct entry *e = &s_nvs[s_nentries++];
    *e = (struct entry){.type = NVS_TYPE_STR, .value = strdup(value), .size = size};
    snprintf(e->ns, sizeof(e->ns), "%s", s_handles[h].ns);
    snprintf(e->key, sizeof(e->key), "%s", key);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    esp_err_t err;
    if (!handle_ok(h)) return ESP_ERR_NVS_INVALID_HANDLE;
    if (s_handles[h].mode == NVS_READONLY) return ESP_ERR_NVS_READ_ONLY;
    if (!name_ok(key, &err)) return err;
    if (s_fail.erase) return s_fail.erase;
    const int i = find_entry(s_handles[h].ns, key);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    drop_entry(i, s_handles[h].mode == NVS_READWRITE_PURGE);
    return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t h)
{
    if (!handle_ok(h)) return ESP_ERR_NVS_INVALID_HANDLE;
    if (s_handles[h].mode == NVS_READONLY) return ESP_ERR_NVS_READ_ONLY;
    if (s_fail.erase) return s_fail.erase;
    for (int i = s_nentries - 1; i >= 0; i--)
        if (!strcmp(s_nvs[i].ns, s_handles[h].ns))
            drop_entry(i, s_handles[h].mode == NVS_READWRITE_PURGE);
    return ESP_OK;
}

esp_err_t nvs_purge_all(nvs_handle_t h)
{
    if (!handle_ok(h)) return ESP_ERR_NVS_INVALID_HANDLE;
    if (s_handles[h].mode == NVS_READONLY) return ESP_ERR_NVS_READ_ONLY;
    if (s_fail.purge) return s_fail.purge;
    // Only what was erased: the values that are still set stay.
    for (int i = 0; i < s_nleft;) {
        if (strcmp(s_left[i].ns, s_handles[h].ns)) {
            i++;
            continue;
        }
        free(s_left[i].value);
        s_left[i] = s_left[--s_nleft];
    }
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    if (!handle_ok(h)) return ESP_ERR_NVS_INVALID_HANDLE;
    if (s_handles[h].mode == NVS_READONLY) return ESP_ERR_NVS_READ_ONLY;
    s_commits++;
    return s_fail.commit;
}

// What nvs_get_stats() reports. The fake doesn't count entries: the test says.
static nvs_stats_t s_stats;
esp_err_t nvs_get_stats(const char *part_name, nvs_stats_t *out)
{
    CHECK(part_name == NULL && out != NULL);
    memset(out, 0, sizeof(*out)); // as ESP-IDF does when it has no reading
    if (!s_nvs_up) return ESP_ERR_NVS_NOT_INITIALIZED;
    if (s_fail.stats) return s_fail.stats;
    *out = s_stats;
    return ESP_OK;
}

struct nvs_opaque_iterator_t {
    char ns[16], key[16]; // the entry it is at
    nvs_type_t type;
    int at, seen;
};
static bool matches(const struct nvs_opaque_iterator_t *it, int i)
{
    return !strcmp(s_nvs[i].ns, it->ns) && (it->type == NVS_TYPE_ANY || s_nvs[i].type == it->type);
}
static esp_err_t iterator_end(nvs_iterator_t *it, esp_err_t err)
{
    free(*it);
    *it = NULL;
    s_live_iterators--;
    return err;
}
esp_err_t nvs_entry_find(const char *part, const char *ns, nvs_type_t type, nvs_iterator_t *out)
{
    CHECK(!strcmp(part, NVS_DEFAULT_PART_NAME));
    *out = NULL;
    if (!s_nvs_up) return ESP_ERR_NVS_NOT_INITIALIZED;
    if (s_fail.find) return s_fail.find;
    nvs_iterator_t it = calloc(1, sizeof(*it));
    s_live_iterators++;
    snprintf(it->ns, sizeof(it->ns), "%s", ns);
    it->type = type;
    for (it->at = 0; it->at < s_nentries && !matches(it, it->at); it->at++) {
    }
    if (it->at == s_nentries) return iterator_end(&it, ESP_ERR_NVS_NOT_FOUND);
    snprintf(it->key, sizeof(it->key), "%s", s_nvs[it->at].key);
    *out = it;
    return ESP_OK;
}
esp_err_t nvs_entry_next(nvs_iterator_t *it)
{
    if (!it || !*it) return ESP_ERR_INVALID_ARG;
    if (s_fail.next && ++(*it)->seen > s_fail.next_after) return iterator_end(it, s_fail.next);
    // In the flash, erasing an entry moves no other: if the one it was at is
    // gone, the next one is where it was.
    const int was = find_entry((*it)->ns, (*it)->key);
    for ((*it)->at = was >= 0 ? was + 1 : (*it)->at;
         (*it)->at < s_nentries && !matches(*it, (*it)->at); (*it)->at++) {
    }
    if ((*it)->at >= s_nentries) return iterator_end(it, ESP_ERR_NVS_NOT_FOUND);
    snprintf((*it)->key, sizeof((*it)->key), "%s", s_nvs[(*it)->at].key);
    return ESP_OK;
}
esp_err_t nvs_entry_info(const nvs_iterator_t it, nvs_entry_info_t *info)
{
    CHECK(it != NULL);
    const struct entry *e = &s_nvs[it->at];
    *info = (nvs_entry_info_t){.type = e->type};
    snprintf(info->namespace_name, sizeof(info->namespace_name), "%s", e->ns);
    snprintf(info->key, sizeof(info->key), "%s", e->key);
    return ESP_OK;
}
void nvs_release_iterator(nvs_iterator_t it)
{
    if (!it) return;
    free(it);
    s_live_iterators--;
}

esp_err_t nvs_flash_init(void)
{
    const esp_err_t r = s_inits < s_ninit_results ? s_init_results[s_inits] : ESP_OK;
    s_inits++;
    s_nvs_up = r == ESP_OK;
    return r;
}
esp_err_t nvs_flash_erase(void)
{
    s_erases++;
    if (s_erase_result) return s_erase_result;
    while (s_nentries)
        drop_entry(0, true);
    s_nnamespaces = 0;
    return ESP_OK;
}

/* ---- The board: I2C, the clock chip, the battery monitor, the expander ----------- */
static char s_calls[512]; // the order things were started in
static void called(const char *what)
{
    snprintf(s_calls + strlen(s_calls), sizeof(s_calls) - strlen(s_calls), "%s ", what);
}

static struct i2c_master_bus_t *const BUS = (void *)0x100;
esp_err_t bsp_i2c_init(void)
{
    called("i2c");
    return ESP_OK;
}
i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return BUS;
}

static struct {
    bool fails, valid, valid_fails;
    int synced_from, synced_to, backup, quiet;
} rtc;
static struct rx8130_dev_t {
    int dummy;
} s_rtc_dev;
esp_err_t rx8130_new(i2c_master_bus_handle_t bus, uint8_t address, rx8130_handle_t *out)
{
    called("rtc");
    CHECK(bus == BUS && address == RX8130_I2C_ADDRESS);
    *out = (void *)0x1; // as the driver leaves it on failure: not to be used
    if (rtc.fails) return ESP_FAIL;
    *out = &s_rtc_dev;
    return ESP_OK;
}
esp_err_t rx8130_enable_backup(rx8130_handle_t r)
{
    CHECK(r == &s_rtc_dev);
    rtc.backup++;
    return ESP_OK;
}
esp_err_t rx8130_disable_interrupts(rx8130_handle_t r)
{
    CHECK(r == &s_rtc_dev);
    rtc.quiet++;
    return ESP_OK;
}
esp_err_t rx8130_time_is_valid(rx8130_handle_t r, bool *valid)
{
    CHECK(r == &s_rtc_dev);
    *valid = rtc.valid;
    return rtc.valid_fails ? ESP_FAIL : ESP_OK;
}
esp_err_t rx8130_sync_system_from_rtc(rx8130_handle_t r)
{
    CHECK(r == &s_rtc_dev);
    rtc.synced_from++;
    return ESP_OK;
}
esp_err_t rx8130_sync_rtc_from_system(rx8130_handle_t r)
{
    CHECK(r == &s_rtc_dev);
    rtc.synced_to++;
    return ESP_OK;
}

static struct {
    bool fails, read_fails, current_fails;
    float volts, amps;
} ina;
static struct ina226_dev_t {
    int dummy;
} s_ina_dev;
esp_err_t ina226_new(i2c_master_bus_handle_t bus, uint8_t address, const ina226_config_t *cfg,
                     ina226_handle_t *out)
{
    called("ina");
    CHECK(bus == BUS && address == INA226_TAB5_ADDRESS && cfg->shunt_ohms == 0.005f);
    *out = (void *)0x1;
    if (ina.fails) return ESP_FAIL;
    *out = &s_ina_dev;
    return ESP_OK;
}
esp_err_t ina226_read_bus_voltage(ina226_handle_t i, float *volts)
{
    CHECK(i == &s_ina_dev);
    *volts = ina.volts;
    return ina.read_fails ? ESP_FAIL : ESP_OK;
}
esp_err_t ina226_read_current(ina226_handle_t i, float *amps)
{
    CHECK(i == &s_ina_dev);
    *amps = ina.amps;
    return ina.current_fails ? ESP_FAIL : ESP_OK;
}

// The second I/O expander: pin 6 says whether USB power is there, 7 switches
// the charger, 5 quick charge, 4 the power-off pulse.
static struct {
    bool missing, usb, level_fails;
    uint32_t inputs, outputs, push_pull, high;
    char order[64]; // the pins set, in order, with their level
} ex;
static struct esp_io_expander_s {
    int dummy;
} s_ex_dev;
esp_io_expander_handle_t bsp_io_expander1_init(void)
{
    called("expander");
    return ex.missing ? NULL : &s_ex_dev;
}
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t h, uint32_t pins,
                                  esp_io_expander_dir_t dir)
{
    CHECK(h == &s_ex_dev);
    if (dir == IO_EXPANDER_INPUT)
        ex.inputs |= pins;
    else
        ex.outputs |= pins;
    return ESP_OK;
}
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t h, uint32_t pins, uint8_t level)
{
    CHECK(h == &s_ex_dev);
    CHECK(ex.outputs & pins); // an output before it is driven
    if (level)
        ex.high |= pins;
    else
        ex.high &= ~pins;
    for (int p = 0; p < 8; p++)
        if (pins & (1u << p))
            snprintf(ex.order + strlen(ex.order), sizeof(ex.order) - strlen(ex.order), "%d%c ", p,
                     level ? '+' : '-');
    return ESP_OK;
}
esp_err_t esp_io_expander_set_output_mode(esp_io_expander_handle_t h, uint32_t pins,
                                          esp_io_expander_output_mode_t mode)
{
    CHECK(h == &s_ex_dev);
    if (mode == IO_EXPANDER_OUTPUT_MODE_PUSH_PULL) ex.push_pull |= pins;
    return ESP_OK;
}
esp_err_t esp_io_expander_get_level(esp_io_expander_handle_t h, uint32_t pins, uint32_t *level)
{
    CHECK(h == &s_ex_dev && pins == IO_EXPANDER_PIN_NUM_6);
    *level = ex.usb ? pins : 0;
    return ex.level_fails ? ESP_FAIL : ESP_OK;
}

/* ---- The task list -------------------------------------------------------------- */
static TaskStatus_t s_tasks[40];
static int s_ntasks;
static bool s_tasks_grew; // a task is started between the count and the list
UBaseType_t uxTaskGetNumberOfTasks(void)
{
    return (UBaseType_t)s_ntasks;
}
UBaseType_t uxTaskGetSystemState(TaskStatus_t *out, UBaseType_t size, uint32_t *total)
{
    CHECK(total == NULL);
    const int n = s_ntasks + (s_tasks_grew ? 1 : 0);
    if ((int)size < n) return 0; // as FreeRTOS: nothing at all if they don't all fit
    memcpy(out, s_tasks, (size_t)n * sizeof(*out));
    return (UBaseType_t)n;
}
static void add_task(const char *name, uint32_t free_bytes)
{
    s_tasks[s_ntasks++] = (TaskStatus_t){.pcTaskName = name, .usStackHighWaterMark = free_bytes};
}

/* ---- Helpers ------------------------------------------------------------------- */
// NVS as it is after a normal start, without the rest of board_init().
static void nvs_up(void)
{
    s_nvs_up = true;
}
static bool get(const char *ns, const char *key, char *out, size_t cap)
{
    return setting_get(ns, key, out, cap);
}

static char s_each[2048];
static int s_each_calls;
static void collect(const char *key, const char *value)
{
    s_each_calls++;
    snprintf(s_each + strlen(s_each), sizeof(s_each) - strlen(s_each), "%s=%s|", key, value);
}

/* ---- Settings ------------------------------------------------------------------- */
// The plain cases: what is saved comes back, byte for byte.
static void t_get_and_set(void)
{
    nvs_up();
    char v[64];
    CHECK(!get("hosts", "pc", v, sizeof(v)) && !v[0]); // not even the namespace
    CHECK(setting_set("hosts", "pc", "me@pc.local"));
    CHECK(get("hosts", "pc", v, sizeof(v)) && !strcmp(v, "me@pc.local"));
    CHECK(!get("hosts", "nas", v, sizeof(v)) && !v[0]); // the namespace, but not the key
    CHECK(setting_set("hosts", "pc", "you@pc.local"));  // a new value replaces the old
    CHECK(get("hosts", "pc", v, sizeof(v)) && !strcmp(v, "you@pc.local"));
    CHECK(s_nentries == 1);
    // Odd bytes: UTF-8, bytes that are no UTF-8 at all, quotes, a newline, a
    // tab. Settings are C strings: everything up to the NUL is kept as it is.
    const char odd[] = "\xc3\xa9t\xc3\xa9 \xff\xfe\x01 \"'\\\n\t\x7f end";
    CHECK(setting_set("hosts", "odd", odd));
    CHECK(get("hosts", "odd", v, sizeof(v)) && !memcmp(v, odd, sizeof(odd)));
    // An empty value is a value, not "none".
    CHECK(setting_set("hosts", "empty", ""));
    strcpy(v, "x");
    CHECK(get("hosts", "empty", v, sizeof(v)) && !v[0]);
    CHECK(setting_exists("hosts", "empty"));
    // The same key in another namespace is another setting.
    CHECK(setting_set("sshpins", "pc", "ssh-ed25519 SHA256:x"));
    CHECK(get("hosts", "pc", v, sizeof(v)) && !strcmp(v, "you@pc.local"));
    // NULL erases; erasing what is not there is no failure.
    CHECK(setting_set("hosts", "pc", NULL));
    CHECK(!get("hosts", "pc", v, sizeof(v)) && !setting_exists("hosts", "pc"));
    CHECK(setting_set("hosts", "pc", NULL));
    CHECK(setting_set("nothing", "pc", NULL));
    CHECK(get("sshpins", "pc", v, sizeof(v)) && !strcmp(v, "ssh-ed25519 SHA256:x"));
    CHECK(s_log_lines == 0);
}

// A value that doesn't fit is refused whole: a cut one could be a shorter key,
// address or password that is still valid, and nobody would notice.
static void t_too_long_for_the_buffer(void)
{
    nvs_up();
    put("vault", "ssh.key", "key-key-key-key-key-", NVS_TYPE_STR); // 20 characters
    char v[32];
    memset(v, '#', sizeof(v));
    CHECK(!get("vault", "ssh.key", v, 20)); // no room for the NUL
    CHECK(v[0] == '\0');
    for (int i = 1; i < 32; i++)
        CHECK(v[i] == '#'); // and not a byte of the value
    CHECK(get("vault", "ssh.key", v, 21) && !strcmp(v, "key-key-key-key-key-"));
    CHECK(!memchr(v + 21, '\0', 11) && v[21] == '#'); // nothing past what was asked
    CHECK(setting_exists("vault", "ssh.key"));        // there is one: it is only too long
    // Numbers: a value too long for one is the fallback, not its first digits.
    put(MY_SETTINGS, "bright", "12345678901234567", NVS_TYPE_STR);
    CHECK(setting_get_int("bright", 70) == 70);
    CHECK(open_handles() == 0);
}

// Numbers are text, in MY_SETTINGS, the namespace from before the project's rename.
static void t_numbers(void)
{
    nvs_up();
    CHECK(setting_get_int("font", 1) == 1);
    CHECK(setting_set_int("font", 2));
    CHECK(!strcmp(value_of("cyberdeck", "font"), "2"));
    CHECK(setting_get_int("font", 1) == 2);
    setting_set_int("bright", -2147483647 - 1); // the longest an int gets
    CHECK(!strcmp(value_of("cyberdeck", "bright"), "-2147483648"));
    CHECK(setting_get_int("bright", 70) == -2147483647 - 1);
    put(MY_SETTINGS, "flip", "yes", NVS_TYPE_STR); // not a number: atoi() makes it 0
    CHECK(setting_get_int("flip", 1) == 0);
    s_fail.commit = ESP_FAIL; // the caller can tell a number that wasn't saved
    CHECK(!setting_set_int("font", 3));
    s_fail.commit = 0;
}

// "Is there one?" may only say no when NVS says so. A "no" while the flash is
// in trouble would make the vault treat a key it can't read as never made.
static void t_exists_on_trouble(void)
{
    char v[8];
    CHECK(setting_exists("vault", "lock")); // NVS did not even start
    CHECK(!get("vault", "lock", v, sizeof(v)));
    nvs_up();
    CHECK(!setting_exists("vault", "lock")); // no namespace: a plain no
    put("vault", "salt", "x", NVS_TYPE_STR);
    CHECK(!setting_exists("vault", "lock")); // the namespace, without the key
    put("vault", "lock", "0123456789", NVS_TYPE_STR);
    CHECK(setting_exists("vault", "lock"));
    s_fail.open = ESP_ERR_NVS_INVALID_STATE;
    CHECK(setting_exists("vault", "lock") && setting_exists("vault", "nothing"));
    CHECK(setting_exists("nothing", "lock"));
    CHECK(!get("vault", "lock", v, sizeof(v)) && !v[0]);
    s_fail.open = 0;
    s_fail.get = ESP_ERR_NVS_INVALID_STATE;
    CHECK(setting_exists("vault", "nothing"));
    CHECK(!get("vault", "lock", v, sizeof(v)) && !v[0]);
    s_fail.get = 0;
    put("vault", "blob", "x", NVS_TYPE_BLOB); // not a string: there is something
    CHECK(setting_exists("vault", "blob") && !get("vault", "blob", v, sizeof(v)));
    CHECK(open_handles() == 0);
}

// A value whose checksum is wrong. setting_exists() only reads the entry's
// header and says yes; reading the value finds the damage, and ESP-IDF erases
// the entry and answers "not found". board.c can't tell that from "never
// there" afterwards: what it can do is not pass on the damaged bytes.
static void t_damaged_value(void)
{
    nvs_up();
    put("wifi", "pass0", "a password", NVS_TYPE_STR);
    s_nvs[0].damaged = true;
    CHECK(setting_exists("wifi", "pass0"));
    char v[32] = "";
    CHECK(!get("wifi", "pass0", v, sizeof(v)));
    CHECK(v[0] == '\0');
    CHECK(!setting_exists("wifi", "pass0"));
}

// A setting that can't be saved says so, keeps the old value whole, and the
// log names the setting but never its value. setting_not_saved() tells the
// console why, in words a person can act on.
static void t_set_fails(void)
{
    nvs_up();
    char v[NVS_MAX_VALUE + 8];
    CHECK(setting_set("wifi", "pass0", "first password"));
    // Full: NVS writes the new value before it erases the old one.
    memset(v, 'p', NVS_ROOM - 10); // room for it, but not for both
    v[NVS_ROOM - 10] = '\0';
    CHECK(!setting_set("wifi", "pass0", v));
    CHECK(logged("Saving wifi/pass0: ESP_ERR_NVS_NOT_ENOUGH_SPACE"));
    CHECK(!strcmp(setting_not_saved(),
                  "Could not save that: the settings memory is full (see troubleshooting)."));
    CHECK(get("wifi", "pass0", v, sizeof(v)) && !strcmp(v, "first password"));
    // Longer than NVS takes at all.
    memset(v, 'q', NVS_MAX_VALUE);
    v[NVS_MAX_VALUE] = '\0';
    CHECK(!setting_set("wifi", "pass1", v));
    CHECK(logged("Saving wifi/pass1: ESP_ERR_NVS_VALUE_TOO_LONG"));
    CHECK(!strcmp(setting_not_saved(), "Could not save that: it is too long."));
    CHECK(setting_set("wifi", "pass1", "fits")); // a success doesn't change the last reason
    CHECK(!strcmp(setting_not_saved(), "Could not save that: it is too long."));
    s_fail.commit = ESP_FAIL;
    CHECK(!setting_set("wifi", "pass0", "second password"));
    CHECK(!strcmp(setting_not_saved(),
                  "Could not save that: the settings memory failed (see the serial log)."));
    CHECK(!setting_set("wifi", "pass0", NULL)); // erasing needs the commit too
    s_fail.commit = 0;
    s_fail.open_rw = ESP_ERR_NVS_INVALID_STATE;
    CHECK(!setting_set("wifi", "pass0", "third password"));
    CHECK(logged("Saving wifi/pass0: ESP_ERR_NVS_INVALID_STATE"));
    // A group that is new takes an entry of its own: opening it can find the memory full
    s_fail.open_rw = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    CHECK(!setting_set("newgroup", "key", "value"));
    CHECK(logged("Saving newgroup/key: ESP_ERR_NVS_NOT_ENOUGH_SPACE"));
    CHECK(strstr(setting_not_saved(), "the settings memory is full"));
    s_fail.open_rw = 0;
    s_fail.erase = ESP_ERR_NVS_INVALID_STATE;
    forget_log();
    CHECK(!setting_set("wifi", "pass0", NULL));
    CHECK(logged("Saving wifi/pass0: ESP_ERR_NVS_INVALID_STATE"));
    s_fail.erase = 0;
    CHECK(!strstr(s_log, "password") && !strstr(s_log, "ppp") && !strstr(s_log, "qqq"));
    CHECK(open_handles() == 0);
}

// Overwriting or erasing a value must not leave the old one readable in the
// flash: that is what the PURGE mode is for (and the vault relies on it when it
// moves a key into the vault or out of it).
static void t_old_values_are_purged(void)
{
    nvs_up();
    CHECK(setting_set("ssh", "key", "OLD-PRIVATE-KEY"));
    CHECK(setting_set("ssh", "key", "NEW-PRIVATE-KEY"));
    CHECK(!in_flash("OLD-PRIVATE-KEY"));
    CHECK(setting_set("ssh", "key", NULL));
    CHECK(!in_flash("NEW-PRIVATE-KEY"));
    // What an older firmware erased without purging: setting_purge() clears
    // it, in that namespace only, and leaves the values that are set.
    leave_behind("ssh", "LEFT-BY-AN-OLD-FIRMWARE");
    leave_behind("wifi", "LEFT-IN-ANOTHER-NAMESPACE");
    put("ssh", "other", "STILL-SET", NVS_TYPE_STR);
    const int commits = s_commits;
    setting_purge("ssh");
    CHECK(!in_flash("LEFT-BY-AN-OLD-FIRMWARE"));
    CHECK(in_flash("LEFT-IN-ANOTHER-NAMESPACE") && in_flash("STILL-SET"));
    CHECK(s_commits == commits + 1);
    CHECK(s_log_lines == 0);
    // Failures: logged by namespace, the handle given back.
    s_fail.purge = ESP_ERR_NVS_INVALID_STATE;
    setting_purge("wifi");
    CHECK(logged("Purging wifi: ESP_ERR_NVS_INVALID_STATE"));
    CHECK(in_flash("LEFT-IN-ANOTHER-NAMESPACE"));
    s_fail.purge = 0;
    s_fail.commit = ESP_FAIL;
    setting_purge("wifi");
    CHECK(logged("Purging wifi: ESP_FAIL"));
    s_fail.commit = 0;
    s_fail.open_rw = ESP_ERR_NVS_NOT_INITIALIZED;
    forget_log();
    setting_purge("wifi"); // can't even open it: nothing to say, nothing to give back
    CHECK(s_log_lines == 0);
    CHECK(open_handles() == 0);
    s_fail.open_rw = 0;

    // setting_clear(): every value of one namespace gone, also from the flash
    // (erased before, too), and the others left as they were.
    put("sshpins", "a", "PIN-A", NVS_TYPE_STR);
    put("sshpins", "b", "PIN-B", NVS_TYPE_STR);
    leave_behind("sshpins", "PIN-ERASED-BEFORE");
    put("hosts", "hub", "HOST-HUB", NVS_TYPE_STR);
    CHECK(setting_clear("sshpins"));
    CHECK(!in_flash("PIN-A") && !in_flash("PIN-B") && !in_flash("PIN-ERASED-BEFORE"));
    CHECK(in_flash("HOST-HUB") && s_log_lines == 0 && open_handles() == 0);
    CHECK(setting_clear("never-written")); // nothing there: nothing to do
    s_fail.erase = ESP_ERR_NVS_INVALID_STATE;
    CHECK(!setting_clear("hosts") && in_flash("HOST-HUB") &&
          logged("Clearing hosts: ESP_ERR_NVS_INVALID_STATE"));
    s_fail.erase = 0;
    s_fail.open_rw = ESP_ERR_NVS_NOT_INITIALIZED;
    CHECK(!setting_clear("hosts") && in_flash("HOST-HUB") && open_handles() == 0);
    s_fail.open_rw = 0;
}

// Names: NVS takes up to 15 characters. A longer one is refused, never cut to
// 15 (which would read or write another setting).
static void t_names(void)
{
    nvs_up();
    char v[16];
    CHECK(setting_set("fifteen-chars-n", "fifteen-chars-k", "ok"));
    CHECK(get("fifteen-chars-n", "fifteen-chars-k", v, sizeof(v)) && !strcmp(v, "ok"));
    CHECK(!setting_set("fifteen-chars-n", "sixteen-chars-ke", "no"));
    CHECK(logged("ESP_ERR_NVS_KEY_TOO_LONG"));
    CHECK(!get("fifteen-chars-n", "sixteen-chars-ke", v, sizeof(v)) && !v[0]);
    CHECK(!setting_set("sixteen-chars-ns", "key", "no"));
    CHECK(!get("sixteen-chars-ns", "key", v, sizeof(v)) && !v[0]);
    CHECK(s_nentries == 1 && !in_flash("no"));
    // A name NVS refuses counts as trouble, not as "there is none".
    CHECK(setting_exists("fifteen-chars-n", "sixteen-chars-ke"));
    CHECK(setting_exists("sixteen-chars-ns", "key"));
}

// setting_each(): every string of one namespace, in the order NVS keeps them,
// each value whole; nothing of other namespaces or types.
static void t_each(void)
{
    nvs_up();
    setting_each("hosts", collect); // no namespace: no calls
    CHECK(s_each_calls == 0 && s_live_iterators == 0);
    CHECK(setting_set("hosts", "pc", "me@pc.local"));
    CHECK(setting_set("sshpins", "pc", "ssh-ed25519 SHA256:abc"));
    CHECK(setting_set("hosts", "nas", "admin@nas.local:2222"));
    put("hosts", "picture", "\x89PNG", NVS_TYPE_BLOB);
    CHECK(setting_set("hosts", "odd", "\xc3\xa9|\xff\n\x01"));
    CHECK(setting_set("hosts", "pc", "me@pc.local:22")); // a new value goes to the end
    setting_each("hosts", collect);
    CHECK(!strcmp(s_each, "nas=admin@nas.local:2222|odd=\xc3\xa9|\xff\n\x01|pc=me@pc.local:22|"));
    CHECK(s_each_calls == 3 && s_live_iterators == 0);
    // Up to 159 characters (a pin of a host name of 64); a longer value is left out, not cut.
    char v[170];
    memset(v, 'a', 159);
    v[159] = '\0';
    CHECK(setting_set("long", "fits", v));
    memset(v, 'b', 160);
    v[160] = '\0';
    CHECK(setting_set("long", "too-long", v));
    s_each[0] = '\0';
    s_each_calls = 0;
    setting_each("long", collect);
    CHECK(s_each_calls == 1 && !strncmp(s_each, "fits=aaaa", 9) && strlen(s_each) == 5 + 159 + 1);
    CHECK(!strchr(s_each, 'b'));
    CHECK(s_live_iterators == 0 && open_handles() == 0);
}

// The list can't be read, or stops half way: what was read is passed on, and
// the iterator is given back either way.
// How full the settings memory is, for `info`: used entries of those that can
// hold settings. The page NVS keeps empty for itself is not counted.
static void t_room(void)
{
    int used = -1, total = -1;
    CHECK(!setting_room(&used, &total)); // NVS not started
    nvs_up();
    // 24 KB: six pages of 126 entries, one of them kept empty
    s_stats = (nvs_stats_t){.used_entries = 412,
                            .free_entries = 344,
                            .available_entries = 218,
                            .total_entries = 756,
                            .namespace_count = 9};
    CHECK(setting_room(&used, &total) && used == 412 && total == 630);
    s_stats = (nvs_stats_t){.used_entries = 630, .free_entries = 126, .total_entries = 756};
    CHECK(setting_room(&used, &total) && used == 630 && total == 630);
    s_fail.stats = ESP_ERR_NVS_INVALID_STATE; // a page it could not read: the numbers are wrong
    CHECK(!setting_room(&used, &total));
    s_fail.stats = 0;
    s_stats = (nvs_stats_t){0};
    CHECK(!setting_room(&used, &total));
}

static void t_each_fails(void)
{
    nvs_up();
    CHECK(setting_set("hosts", "a", "1") && setting_set("hosts", "b", "2") &&
          setting_set("hosts", "c", "3"));
    s_fail.find = ESP_ERR_NO_MEM;
    setting_each("hosts", collect);
    CHECK(s_each_calls == 0 && s_live_iterators == 0);
    s_fail.find = 0;
    s_fail.next = ESP_ERR_NVS_INVALID_STATE;
    s_fail.next_after = 1;
    setting_each("hosts", collect);
    CHECK(!strcmp(s_each, "a=1|b=2|") && s_live_iterators == 0);
    s_fail.next = 0;
    // A value that can't be read is left out, the others still come.
    s_each[0] = '\0';
    s_nvs[1].damaged = true;
    setting_each("hosts", collect);
    CHECK(!strcmp(s_each, "a=1|c=3|") && s_live_iterators == 0 && open_handles() == 0);
}

/* ---- Start: NVS, clock, charger, battery monitor --------------------------------- */
static void t_start(void)
{
    put(MY_SETTINGS, "tz", "CET-1CEST,M3.5.0,M10.5.0/3", NVS_TYPE_STR);
    rtc.valid = true;
    board_init();
    CHECK(s_inits == 1 && s_erases == 0 && !board_settings_were_reset());
    // NVS first (the clock reads its time zone from it), then the bus and the chips on it.
    CHECK(!strcmp(s_calls, "i2c rtc expander ina "));
    CHECK(!strcmp(getenv("TZ"), "CET-1CEST,M3.5.0,M10.5.0/3"));
    CHECK(rtc.backup == 1 && rtc.quiet == 1 && rtc.synced_from == 1);
    board_clock_from_network();
    CHECK(rtc.synced_to == 1);
    // The charger: the three inputs, the power-off pulse held low, quick charge,
    // a pause, and only then the charger on; all push-pull.
    CHECK(ex.inputs == (IO_EXPANDER_PIN_NUM_6 | IO_EXPANDER_PIN_NUM_1 | IO_EXPANDER_PIN_NUM_2));
    CHECK(!strcmp(ex.order, "4- 5- 7+ "));
    CHECK(ex.push_pull == (IO_EXPANDER_PIN_NUM_4 | IO_EXPANDER_PIN_NUM_5 | IO_EXPANDER_PIN_NUM_7));
    CHECK(stub_now_us == 50000);
    CHECK(s_log_lines == 0);
    // The time zone the `tz` command sets: saved, and used at once.
    board_set_tz("UTC0");
    CHECK(!strcmp(value_of(MY_SETTINGS, "tz"), "UTC0") && !strcmp(getenv("TZ"), "UTC0"));
}

// The clock chip's time is only taken when the chip says it is valid; without
// the chip, nothing is synced either way. No saved zone, or one too long for
// the buffer: the default from Kconfig.
static void t_start_without_clock(void)
{
    rtc.fails = true;
    put(MY_SETTINGS, "tz", "a time zone far longer than the sixty-four characters the buffer has",
        NVS_TYPE_STR);
    board_init();
    CHECK(!strcmp(getenv("TZ"), CONFIG_TELPHER_TZ));
    CHECK(rtc.backup == 0 && rtc.synced_from == 0);
    board_clock_from_network(); // the handle the driver left is not used
    CHECK(rtc.synced_to == 0);
}
static void t_clock_not_valid(void)
{
    board_init(); // valid is false: the chip lost its time
    CHECK(!strcmp(getenv("TZ"), CONFIG_TELPHER_TZ));
    CHECK(rtc.backup == 1 && rtc.synced_from == 0);
    rtc.valid = true;
    rtc.valid_fails = true;
    board_clock_from_network();
    CHECK(rtc.synced_to == 1);
}

// Full, or written by a newer NVS: erased once, and the console says so later.
static void erased_at_start(esp_err_t first)
{
    put("vault", "lock", "gone", NVS_TYPE_STR);
    s_init_results[0] = first;
    s_ninit_results = 1;
    board_init();
    CHECK(s_inits == 2 && s_erases == 1 && board_settings_were_reset());
    CHECK(logged("all settings are gone") && logged(esp_err_to_name(first)));
    CHECK(s_nentries == 0 && !setting_exists("vault", "lock"));
    CHECK(setting_set("vault", "lock", "new")); // and it works again
}
static void t_nvs_full(void)
{
    erased_at_start(ESP_ERR_NVS_NO_FREE_PAGES);
}
static void t_nvs_newer(void)
{
    erased_at_start(ESP_ERR_NVS_NEW_VERSION_FOUND);
}

// Anything else is a fault nothing can work around: the board stops (and
// restarts) rather than run on without settings, and nothing is erased.
static void t_nvs_broken(void)
{
    s_init_results[0] = ESP_ERR_NVS_PART_NOT_FOUND;
    s_ninit_results = 1;
    board_init(); // aborts
}
static void t_nvs_erase_fails(void)
{
    s_init_results[0] = ESP_ERR_NVS_NO_FREE_PAGES;
    s_ninit_results = 1;
    s_erase_result = ESP_FAIL;
    board_init(); // aborts
}
static void t_nvs_still_broken(void)
{
    s_init_results[0] = ESP_ERR_NVS_NO_FREE_PAGES;
    s_init_results[1] = ESP_ERR_NVS_NO_FREE_PAGES;
    s_ninit_results = 2;
    board_init(); // aborts
}

/* ---- Battery -------------------------------------------------------------------- */
static void t_battery(void)
{
    ex.usb = true;
    board_init();
    ina.volts = 7.2f;
    ina.amps = -0.5f; // the current reads negative while charging
    battery_t b = board_battery();
    CHECK(b.valid && b.usb && b.charging &&
          b.percent == 7); // 7.2 V is the charger's push: about 7.1 V in the cells
    ina.amps = 0.3f;
    b = board_battery();
    CHECK(b.valid && b.usb && !b.charging);
    ina.amps = -0.02f; // too little to call it charging, from off
    CHECK(!board_battery().charging);
    ina.amps = -0.5f;
    CHECK(board_battery().charging);
    ina.amps = -0.02f; // once on, a taper keeps it on
    CHECK(board_battery().charging);
    ina.amps = -0.005f;
    CHECK(!board_battery().charging);
    ina.volts = 8.35f; // full: the charger has all but stopped
    ina.amps = -0.03f;
    CHECK(board_battery().percent == 100);
    ina.volts = 7.2f;
    ex.usb = false;
    ina.amps = -0.5f;
    b = board_battery();
    CHECK(!b.usb && !b.charging); // no USB power: whatever the current, not charging
    ina.volts = 9.1f;
    CHECK(board_battery().percent == 100);
    ina.volts = 5.5f; // a battery, nearly empty
    b = board_battery();
    CHECK(b.valid && b.percent == 0);
    ina.volts = 4.9f; // none fitted
    CHECK(!board_battery().valid);
    ex.usb = true;
    ex.level_fails = true;
    ina.volts = 8.0f;
    CHECK(!board_battery().usb);
    ina.read_fails = true;
    b = board_battery();
    CHECK(!b.valid && !b.usb && !b.charging && b.percent == 0);
    // The voltage read, the current not: no half reading, the status bar shows none
    ina.read_fails = false;
    ex.level_fails = false;
    ina.current_fails = true;
    ina.amps = -0.5f;
    b = board_battery();
    CHECK(!b.valid && !b.usb && !b.charging && b.percent == 0);
}
static void t_battery_without_chips(void)
{
    ina.fails = true;
    ex.missing = true;
    board_init();
    CHECK(ex.inputs == 0 && !ex.order[0]); // no expander, no charger to switch
    CHECK(!board_battery().valid);
    ina.fails = false;
    ina.volts = 8.0f;
    CHECK(!board_battery().valid); // the handle the driver left is not used
}
static void t_battery_without_expander(void)
{
    ex.missing = true;
    board_init();
    ina.volts = 7.8f;
    ina.amps = -1.0f;
    const battery_t b = board_battery();
    CHECK(b.valid && !b.usb && !b.charging);
}

/* ---- The stack log -------------------------------------------------------------- */
static void t_log_stacks(void)
{
    add_task("main", 1200);
    add_task("IDLE0", 640);
    add_task("a-task-name-that-is-long", 96); // FreeRTOS names have up to 16 characters
    board_log_stacks("at start");
    CHECK(s_log_lines == 1);
    CHECK(logged(
        "stack: Stack never used (bytes), at start: main=1200 IDLE0=640 a-task-name-that=96\n"));
    // Many tasks: several whole lines, never one cut short.
    forget_log();
    s_ntasks = 0;
    static char names[30][17];
    for (int i = 0; i < 30; i++) {
        snprintf(names[i], sizeof(names[i]), "task-number-00%02u", (unsigned)i % 100u);
        add_task(names[i], 4000000000u - i);
    }
    board_log_stacks("after ssh");
    CHECK(s_log_lines > 1 && s_longest_line < 160);
    for (int i = 0; i < 30; i++) {
        char want[40];
        snprintf(want, sizeof(want), " %s=%u", names[i], 4000000000u - i);
        CHECK(logged(want));
    }
    // A task that starts between counting and listing: there is room for it.
    forget_log();
    s_tasks_grew = true;
    s_tasks[s_ntasks] = (TaskStatus_t){.pcTaskName = "late", .usStackHighWaterMark = 7};
    board_log_stacks("x");
    CHECK(logged(" late=7\n"));
    // No tasks at all: nothing to say.
    forget_log();
    s_ntasks = 0;
    s_tasks_grew = false;
    board_log_stacks("x");
    CHECK(s_log_lines == 0);
}

// A long "when": the header used to take the whole line, and the next task's
// entry was written past the end of the line's buffer (and lost).
static void t_log_stacks_long_when(void)
{
    add_task("main", 1200);
    add_task("IDLE0", 640);
    char when[300];
    memset(when, 'w', sizeof(when) - 1);
    when[sizeof(when) - 1] = '\0';
    board_log_stacks(when);
    CHECK(logged(" main=1200") && logged(" IDLE0=640"));
    CHECK(s_longest_line < 160);
}

/* ---- Running the tests ---------------------------------------------------------- */
static int run(const char *name, void (*test)(void), bool aborts)
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_log = on_log;
        if (aborts) { // the abort is the test's success: don't let ASan report it
            signal(SIGABRT, SIG_DFL);
            if (!freopen("/dev/null", "w", stderr)) exit(1);
        }
        test();
        CHECK(open_handles() == 0 && s_live_iterators == 0);
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = aborts ? WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT
                           : WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s board %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t)        failed += run(#t + 2, t, false)
#define RUN_ABORTS(t) failed += run(#t + 2, t, true)

int main(void)
{
    int failed = 0;
    RUN(t_get_and_set);
    RUN(t_too_long_for_the_buffer);
    RUN(t_numbers);
    RUN(t_exists_on_trouble);
    RUN(t_damaged_value);
    RUN(t_set_fails);
    RUN(t_old_values_are_purged);
    RUN(t_names);
    RUN(t_each);
    RUN(t_each_fails);
    RUN(t_room);
    RUN(t_start);
    RUN(t_start_without_clock);
    RUN(t_clock_not_valid);
    RUN(t_nvs_full);
    RUN(t_nvs_newer);
    RUN_ABORTS(t_nvs_broken);
    RUN_ABORTS(t_nvs_erase_fails);
    RUN_ABORTS(t_nvs_still_broken);
    RUN(t_battery);
    RUN(t_battery_without_chips);
    RUN(t_battery_without_expander);
    RUN(t_log_stacks);
    RUN(t_log_stacks_long_when);
    printf(failed ? "%d test(s) of board.c failed\n" : "board.c: all tests passed\n", failed);
    return failed != 0;
}
