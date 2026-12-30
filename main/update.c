/*
 * Installing a new version of this app over the network.
 *
 * Works with: manifest.c (reads and checks the signed manifest), trial_rule.h
 * (what one try of a new version proves), ssh.c (ssh_fetch() brings the
 * files), shell.c (runs `update` and calls update_trial_check()), main.c
 * (update_start()) and tools/publish.py, which makes what this file fetches.
 * docs/how-it-works.md lists it under updates; docs/updates.md is the guide.
 *
 * The flash chip is divided into partitions, named areas with a fixed place
 * and size (partitions.csv). Two of them, ota_0 and ota_1, are "OTA slots"
 * (over the air): each can hold a whole app. A small partition, otadata, says
 * which slot to start. The bootloader, the first program that runs after a
 * reset, reads it and starts that app. The running one downloads the new one
 * into the other place, checks it, and restarts:
 *
 *   fetch the manifest over SSH -> check its two signatures -> newer than us? ask
 *   -> fetch the image, straight into the other place -> check its hash
 *   -> restart into it "on trial" -> can it still fetch the manifest, and is
 *   the tunnel up? keep it : next restart goes back
 *
 * Who is trusted: only the two keys that sign updates, which stay on the
 * computer that builds them. The server merely stores the files. If someone
 * took it over, they could withhold an update, but not make us run anything:
 * a signature would be wrong, or the version not newer than the one we have.
 *
 * Both signatures, Ed25519 and ML-DSA, must be right (manifest.h). They come in
 * the file `manifest2`. The server also has `manifest`, with the first one only,
 * for versions from before the second. This one never installs by it: whoever
 * can forge Ed25519 would only have to leave the second signature out.
 *
 * The trial is the bootloader's (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE): an
 * app that hasn't called esp_ota_mark_app_valid_cancel_rollback() by the time
 * of the next restart, whatever caused it, is not started again.
 * That is "rollback": the bootloader goes back to the slot that worked before,
 * so a new version that crashes at start can't lock you out. The trap: a
 * version that starts but can no longer fetch updates would be kept, and then
 * only a USB cable helps. That is why the trial also tries the update path.
 *
 * Most ESP-IDF functions return an esp_err_t: ESP_OK (0) or an error code,
 * which esp_err_to_name() turns into words for the log.
 */
#include "update.h"

#include <sodium.h>
#include <string.h>

#include "app.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "manifest.h"
#include "trial_rule.h"
#include "vault.h"
#include "vpn.h"

// The public halves of your signing keys, made by `tools/publish.py --key`.
// They are not in the repository: nobody should install what somebody else has
// signed just because they didn't choose. Without them this app installs no
// updates. main/CMakeLists.txt sets these two when the files exist, and stops if
// there is only one of them: a build that checked one signature would undo the
// second, and one that quietly had updates off would need USB to repair.
#if defined(TELPHER_UPDATE_KEY) != defined(TELPHER_UPDATE_KEY_PQ)
#error "Only one of main/update_key.h and main/update_key_pq.h: see main/CMakeLists.txt"
#endif
#ifdef TELPHER_UPDATE_KEY
#include "update_key.h"
#include "update_key_pq.h"
#define HAVE_KEY 1
#else
static const uint8_t UPDATE_KEY[32], UPDATE_KEY_PQ[MLDSA65_KEY_LEN];
#define HAVE_KEY 0
#endif
_Static_assert(sizeof(UPDATE_KEY) == 32 && sizeof(UPDATE_KEY_PQ) == MLDSA65_KEY_LEN,
               "the update keys' sizes");

// What another version can read about this one in its slot, before it starts it:
// how many signatures it wants on an update. ESP-IDF puts this section right
// behind the app description (its "custom structure"), so its place in every
// image is known. Versions from before the second signature have other data
// there. Don't change what is in it, only add at the end.
typedef struct {
    char magic[12];      // APP_NOTES_MAGIC
    uint32_t signatures; // 2, or 0: built without keys, it installs no updates
} app_notes_t;
#define APP_NOTES_MAGIC "telpher-app" // with its '\0' as long as the field
// After the headers of the image (24 bytes) and of its first part (8), and the
// app description (256): esp_image_header_t, esp_image_segment_header_t, esp_app_desc_t
#define APP_NOTES_AT (24 + 8 + 256)
extern const app_notes_t app_notes; // main/CMakeLists.txt has the linker keep it
const app_notes_t
    __attribute__((section(".rodata_custom_desc"))) app_notes = {APP_NOTES_MAGIC, HAVE_KEY ? 2 : 0};

static const char *TAG = "update"; // shown in front of each line of the log
// volatile: several tasks read and write these, so the compiler must not keep
// a copy in a register. Each is one word, so a read never sees half a write.
static volatile bool s_trial;

// What the check of the update path found (update_trial_check)
typedef enum { UNPROVED, PROVED, CANT_PROVE, DISPROVED } proof_t;
static volatile proof_t s_proof;
static volatile uint32_t s_check_began_s; // of the attempt now running; 0: none
// An attempt may take minutes on a slow network: every wait in ssh.c has its
// own limit, but they add up. So not the time of the whole attempt counts,
// only how long ssh_progress() stood still. No wait there is longer than 30 s:
// twice that without a step means it hangs.
#define STILL_LIMIT_S 60

const char *update_version(void) { return esp_app_get_description()->version; }
bool update_on_trial(void) { return s_trial; }
const char *update_signatures(void)
{
    return HAVE_KEY ? "Ed25519 and ML-DSA-65" : NULL;
}

/* ---- The trial -------------------------------------------------------------- */
// Ends the trial: the bootloader starts this version from now on. False: the
// note in otadata could not be written, so the trial goes on.
static bool keep(void)
{
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) s_trial = false;
    ESP_LOGI(TAG, "Keeping version %s: %s", update_version(), esp_err_to_name(err));
    return err == ESP_OK;
}

static uint32_t uptime_s(void) { return esp_timer_get_time() / 1000000 + 1; } // never 0

// Back to the version before, for good: the bootloader won't start this one again.
static void go_back(const char *why)
{
    ESP_LOGE(TAG, "Version %s goes back: %s", update_version(), why);
    s_proof = DISPROVED;
    s_check_began_s = 0;
    vTaskDelay(pdMS_TO_TICKS(500)); // time to read why
    esp_ota_mark_app_invalid_rollback_and_reboot(); // returns only if it can't: then the next restart goes back
    ESP_LOGE(TAG, "Could not go back");
}

// What must work is what the next update needs: the console, Wi-Fi, the tunnel,
// our keys (so it waits for the passphrase), and SSH to the update host, which
// update_trial_check() tries out. If those broke, only a USB cable would help.
// Ten good seconds in a row, and that check, will do. A crash in between
// restarts the Tab5, and the bootloader then starts the old version; a check
// that hangs, nothing moving for STILL_LIMIT_S, is ended here the same way.
// This runs as a FreeRTOS task of its own (a thread, see xTaskCreate() below)
// that looks once a second, and ends itself with vTaskDelete(NULL).
static void trial_task(void *arg)
{
    // ssh_progress() as last seen, and since when. Static: test/update_unit.c
    // runs this task in pieces.
    static uint32_t progress, moved_s;
    for (int good = 0; s_trial && (good < 10 || s_proof == UNPROVED || s_proof == DISPROVED); vTaskDelay(pdMS_TO_TICKS(1000))) {
        const vpn_state_t vpn = vpn_state();
        good = shell_running() && vault_state() != VAULT_LOCKED && net_info().state == NET_UP && (vpn == VPN_UP || vpn == VPN_NONE) ? good + 1 : 0;
        const uint32_t began = s_check_began_s;
        if (!began) continue;
        // A new attempt starts the clock again: the pause before it is no hang.
        if (ssh_progress() != progress || moved_s < began) {
            progress = ssh_progress();
            moved_s = uptime_s();
        }
        if (uptime_s() - moved_s > STILL_LIMIT_S) go_back("the check of the update path hangs");
    }
    if (s_trial) keep();
    vTaskDelete(NULL);
}

// Is this a new version that has not proved itself yet? When the bootloader
// first starts a freshly installed slot, it marks it PENDING_VERIFY, and it
// stays so until keep() or until it is given up.
void update_start(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *here = esp_ota_get_running_partition();
    s_trial = esp_ota_get_state_partition(here, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
    ESP_LOGI(TAG, "Version %s in %s%s", update_version(), here->label, s_trial ? ", on trial" : "");
    // 4 KB of stack and priority 3: it does little and only needs to run now and
    // then. A higher number runs first when several tasks are ready.
    if (s_trial) xTaskCreate(trial_task, "trial", 4096, NULL, 3, NULL);
}

/* ---- Download --------------------------------------------------------------- */
// Where to get the files (names from the project's first name: servers
// already set up for them keep working). The first way is for a server that lets our key
// do only certain things (see docs/updates.md); an ordinary account has `cat`.
// The old manifest is asked for on trial only, when there is no manifest2.
typedef enum { MANIFEST2, OLD_MANIFEST, IMAGE } file_t;
static const char *const WAYS[][3] = {
    {"cyberdeck-update manifest2", "cyberdeck-update manifest", "cyberdeck-update image"},
    {"cat cyberdeck/manifest2", "cat cyberdeck/manifest", "cat cyberdeck/image"},
};

typedef struct {
    char text[MANIFEST2_MAX];
    size_t len;
} small_file_t;

// ssh_fetch() hands over the output piece by piece. A manifest is small: more
// than MANIFEST2_MAX bytes is not one, and false stops the download.
static bool take_manifest(void *ctx, const void *data, size_t n)
{
    small_file_t *f = ctx;
    if (n > sizeof(f->text) - f->len) return false;
    memcpy(f->text + f->len, data, n);
    f->len += n;
    return true;
}

// The next way only if the command there failed: the server is fine, it just
// doesn't know this way. An empty answer counts as failed too: a server's `case`
// for our key (docs/updates.md) that lacks this file says nothing and ends well.
static ssh_result_t fetch_manifest(const ssh_target_t *t, file_t which, small_file_t *f, int *way)
{
    ssh_result_t r = SSH_FAILED;
    for (*way = -1; r == SSH_FAILED && *way < 1;) {
        f->len = 0;
        r = ssh_fetch(t, WAYS[++*way][which], take_manifest, f);
        if (r == SSH_ENDED && !f->len) r = SSH_FAILED;
    }
    return r;
}

// Is f the genuine manifest2? Both signatures, or it is nothing.
static bool read_manifest(const small_file_t *f, manifest_t *m)
{
    const char *why;
    if (manifest_read(f->text, f->len, UPDATE_KEY, UPDATE_KEY_PQ, m, &why)) return true;
    ESP_LOGW(TAG, "manifest2, %u bytes: %s", (unsigned)f->len, why);
    return false;
}

// The saved host that has the updates: `update from NAME`, or else the host the
// console connects to by itself (setting "auto").
static bool update_host(char *out, size_t cap) { return setting_get(MY_SETTINGS, "update", out, cap) || setting_get(MY_SETTINGS, "auto", out, cap); }

// The download of the image while it runs: where it goes, the hash so far, and
// the first error from writing the flash.
typedef struct {
    esp_ota_handle_t ota;
    crypto_hash_sha256_state sha;
    uint32_t size, done;
    int shown;
    esp_err_t err;
} image_t;

// Each piece goes straight into the other slot and into the hash. The image is
// megabytes and RAM is not, so it is never held in memory as a whole.
static bool take_image(void *ctx, const void *data, size_t n)
{
    image_t *im = ctx;
    if (n > im->size - im->done) return false; // more than was signed
    im->err = esp_ota_write(im->ota, data, n);
    if (im->err != ESP_OK) return false;
    crypto_hash_sha256_update(&im->sha, data, n);
    im->done += n;
    const int percent = (uint64_t)im->done * 100 / im->size;
    if (percent != im->shown) {
        im->shown = percent;
        char bar[41];
        for (int i = 0; i < 40; i++) bar[i] = i < percent * 40 / 100 ? '#' : '.';
        bar[40] = '\0';
        con_printf("\r  [%s] %3d %%", bar, percent);
    }
    return true;
}

// Downloads the image into the other slot and makes it the one to start next.
// True only if its size and hash are what the signed manifest says and ESP-IDF
// found it a valid app of the same version. Anything less, and the half-written
// slot is given up: the running version stays, nothing is lost.
static bool install(const ssh_target_t *t, const manifest_t *m, const char *command)
{
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    static image_t im;
    memset(&im, 0, sizeof(im));
    im.size = m->size;
    im.shown = -1;
    if (!other || m->size > other->size) {
        con_printf(C_ERR "There is no room for it." C_0 " The flash layout has to be changed over USB.\n");
        return false;
    }
    // Erases as it goes, instead of everything first with the screen frozen.
    im.err = esp_ota_begin(other, OTA_WITH_SEQUENTIAL_WRITES, &im.ota);
    if (im.err != ESP_OK) {
        con_printf(C_ERR "Can't write: %s" C_0 "\n", esp_err_to_name(im.err));
        return false;
    }
    crypto_hash_sha256_init(&im.sha);
    con_printf("Downloading. Ctrl+C stops it; this version stays until the new one is complete.\n");
    const int64_t t0 = esp_timer_get_time();
    const bool fetched = ssh_fetch(t, command, take_image, &im) == SSH_ENDED;
    con_printf("\n");
    uint8_t hash[32];
    crypto_hash_sha256_final(&im.sha, hash);
    if (im.err != ESP_OK) con_printf(C_ERR "Writing failed: %s" C_0 "\n", esp_err_to_name(im.err));
    else if (!fetched || im.done != im.size) con_printf(C_ERR "The download is not complete." C_0 "\n");
    else if (sodium_memcmp(hash, m->sha256, 32) != 0) con_printf(C_ERR "This is not the image that was signed." C_0 "\n");
    else {
        im.err = esp_ota_end(im.ota); // reads it back from the flash and checks it once more
        esp_app_desc_t d;
        if (im.err == ESP_OK) im.err = esp_ota_get_partition_description(other, &d);
        if (im.err == ESP_OK && strcmp(d.version, m->version)) im.err = ESP_ERR_INVALID_VERSION;
        if (im.err == ESP_OK) im.err = esp_ota_set_boot_partition(other);
        if (im.err != ESP_OK) con_printf(C_ERR "The image is damaged: %s" C_0 "\n", esp_err_to_name(im.err));
        else con_printf(C_OK "Installed" C_0 ": %lu KB in %d s.\n", (unsigned long)im.done / 1024, (int)((esp_timer_get_time() - t0) / 1000000));
        return im.err == ESP_OK;
    }
    esp_ota_abort(im.ota);
    return false;
}

/* ---- Can this version still fetch updates? ----------------------------------- */
// A new version on trial tries out the way the next update will come: log in
// to the update host with our key and fetch the signed manifest, as `update`
// does. Which version it offers doesn't matter, only that it is genuine.
// This runs in the shell task between commands: there the key exchange has
// the 40 KB of stack it needs, and nothing else uses ssh.c or the console.
//
// Only what the right server itself says counts against this version (see
// trial_rule.h), and only if it says so every time. What may be the network's
// or the server's doing leaves the old rule, ten good seconds: no answer at
// all, Wi-Fi gone, a key exchange that fails, a connection that breaks off, a
// host key that has changed, a password nobody is there to type.

static small_file_t s_file; // manifest2, also for `update`; or the old manifest

// Wi-Fi is up, and if the host is reached through the tunnel, the tunnel too.
static bool route_up(const ssh_target_t *t) { return net_info().state == NET_UP && (!vpn_covers(t->host) || vpn_state() == VPN_UP); }

// Also the tunnel, if there is one: a name may only be found through it.
static bool all_up(void)
{
    const vpn_state_t vpn = vpn_state();
    return net_info().state == NET_UP && (vpn == VPN_UP || vpn == VPN_NONE);
}

// One try of the update path. s_check_began_s lets trial_task() watch it for a
// hang. *only_old: the server has the genuine old manifest but no manifest2.
static attempt_t attempt(const ssh_target_t *t, bool *only_old)
{
    manifest_t m;
    int way;
    *only_old = false;
    if (!route_up(t)) return UNSURE;
    s_check_began_s = uptime_s();
    ssh_result_t r = fetch_manifest(t, MANIFEST2, &s_file, &way);
    if (r == SSH_FAILED) { // no manifest2. Is this the right server, and only that is missing?
        r = fetch_manifest(t, OLD_MANIFEST, &s_file, &way);
        s_check_began_s = 0;
        *only_old = r == SSH_ENDED && manifest_old_genuine(s_file.text, s_file.len, UPDATE_KEY);
        ESP_LOGI(TAG, "Trial: no manifest2; the old manifest: %d%s", r,
                 *only_old ? ", genuine" : "");
        return trial_old_manifest(r, *only_old);
    }
    s_check_began_s = 0;
    const bool genuine = r == SSH_ENDED && read_manifest(&s_file, &m);
    ESP_LOGI(TAG, "Trial: fetching manifest2: %d%s", r,
             r != SSH_ENDED ? ""
             : genuine      ? ", genuine"
                            : ", not genuine");
    if (r == SSH_ENDED && !genuine) con_printf(C_ERR "What came is not the signed update information." C_0 "\n");
    return trial_attempt(r, genuine);
}

void update_trial_check(void)
{
    static bool waited;
    char from[110] = "";
    ssh_target_t t;
    if (!s_trial || s_proof != UNPROVED || vault_state() == VAULT_LOCKED) return; // it needs our key
    con_questions(false);
    const bool known = HAVE_KEY && update_host(from, sizeof(from)) && shell_parse_target(from, &t);
    con_questions(true);
    if (!known) {
        ESP_LOGI(TAG, "Trial: no update host to try");
        s_proof = CANT_PROVE;
        return;
    }
    if (!waited && !all_up()) { // once, at the start, while Wi-Fi and the tunnel come up
        key_event_t k;
        con_printf(C_DIM "Waiting for the network, to try out this new version. Any key: later." C_0 "\n");
        while (!all_up() && uptime_s() < 90 && !keys_get(&k, 250)) {}
    }
    waited = true;
    if (!route_up(&t)) return; // again before the next prompt
    con_printf("Version %s is on trial: can it still fetch updates from %s?\n", update_version(), from);
    con_questions(false); // nobody may be watching
    attempt_t a = UNSURE;
    bool only_old = false;
    int tries = 0, broken = 0;
    for (; tries < 3 && (a == UNSURE || a == BROKEN); tries++) {
        if (tries) {
            con_printf(C_DIM "Trying again in %d s." C_0 "\n", tries * 10);
            vTaskDelay(pdMS_TO_TICKS(tries * 10000)); // a network that comes and goes gets a chance
        }
        a = attempt(&t, &only_old);
        broken += a == BROKEN;
    }
    con_questions(true);
    // Meanwhile trial_task() found the check hanging and gave this version up,
    // but couldn't restart. That stands, even if the check came back after all.
    if (s_proof == DISPROVED) {
        con_printf(C_ERR "The check hung." C_0 " The next restart goes back.\n");
        return;
    }
    if (a == WORKS) {
        ESP_LOGI(TAG, "Trial: the update path works");
        con_printf(C_OK "It can." C_0 "\n");
        s_proof = PROVED;
    } else if (broken == tries) {
        con_printf(C_ERR "It can't%s" C_0 " Going back to the version before, restarting...\n",
                   only_old ? ": the server has no manifest2." : ".");
        go_back(only_old ? "the server has no manifest2" : "it can't fetch updates");
        con_printf(C_ERR "That failed." C_0 " The next restart goes back.\n");
    } else {
        ESP_LOGW(TAG, "Trial: could not try out the update path");
        con_printf("Could not try it out. It stays once Wi-Fi and the tunnel have worked for ten seconds.\n");
        s_proof = CANT_PROVE;
    }
}

/* ---- The command ------------------------------------------------------------- */
// The 300 ms let the console show the last line before the chip resets.
static void restart(void)
{
    con_printf("Restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

static bool yes(const char *question)
{
    char a[8];
    return con_ask(question, a, sizeof(a), false) && (a[0] | 32) == 'y';
}

// Is the version `update back` would start older than the preshared key? With
// two slots it is the one in the other. One that can't be read counts as older:
// a warning too many costs less than a tunnel that fails without one.
static bool before_knows_no_psk(void)
{
    esp_app_desc_t d;
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    return !other || esp_ota_get_partition_description(other, &d) != ESP_OK ||
           version_newer(VPN_PSK_SINCE, d.version);
}

// Does the version `update back` would start check both signatures, as this one
// does? It says so itself, in its slot (app_notes_t). One that can't be read, or
// was built without keys, counts as no.
static bool before_checks_both(void)
{
    app_notes_t n;
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    return other && esp_partition_read(other, APP_NOTES_AT, &n, sizeof(n)) == ESP_OK &&
           !memcmp(n.magic, APP_NOTES_MAGIC, sizeof(n.magic)) && n.signatures >= 2;
}

// `update`, `update from NAME`, `update keep`, `update back` (shell.c). Each
// answer is printed to the console.
void cmd_update(int argc, char **argv)
{
    char from[110];
    if (argc == 3 && !strcmp(argv[1], "from")) {
        if (!shell_unlock()) return; // where code comes from is whom to trust: the passphrase, if there is one
        if (!setting_set(MY_SETTINGS, "update", argv[2])) {
            con_not_saved();
            return;
        }
        con_printf("Updates come from %s.\n", argv[2]);
        return;
    }
    if (argc == 2 && !strcmp(argv[1], "keep")) {
        con_printf(!s_trial ? "This version isn't on trial.\n" : keep() ? "Keeping this version.\n" : C_ERR "That failed." C_0 "\n");
        return;
    }
    if (argc == 2 && !strcmp(argv[1], "back")) {
        if (!esp_ota_check_rollback_is_possible()) con_printf("There is no earlier version to go back to.\n");
        else if (!shell_unlock()) return; // an older version may have holes that were closed since
        else {
            // An older version starts the tunnel without it, the hub refuses
            // that, and if updates come through the tunnel the only way
            // forward again is USB (docs/updates.md).
            if (vpn_psk() == SECRET_OK && before_knows_no_psk()) {
                con_printf(C_ERR "The version before knows no WireGuard preshared key" C_0
                                 " (it is older than " VPN_PSK_SINCE "):\n"
                                 "the hub would refuse its tunnel. First " C_HI "vpn psk off" C_0
                                 ", and remove it on the hub too.\n");
            }
            if (HAVE_KEY && !before_checks_both()) {
                con_printf(C_ERR
                           "The version before does not check both signatures on updates." C_0
                           " While it\nruns, a forged Ed25519 signature alone could be enough. "
                           "Update again soon.\n");
            }
            if (yes("Go back to the version before this one? (yes/no) ")) {
                con_printf("Restarting...\n");
                vTaskDelay(pdMS_TO_TICKS(300));
                esp_ota_mark_app_invalid_rollback_and_reboot(); // returns only if it can't
                con_printf(C_ERR "That failed." C_0 "\n");
            }
        }
        return;
    }
    if (argc != 1) {
        con_printf("usage: update              is there a new version? install it\n"
                   "       update from NAME    the saved host that has them (see: host)\n"
                   "       update keep         end the trial of a new version, and keep it\n"
                   "       update back         return to the version before this one\n");
        return;
    }
    con_printf("This is version %s%s.\n", update_version(), s_trial ? ", on trial" : "");
    if (s_trial) {
        con_printf("It is kept once the passphrase (if you set one), Wi-Fi and the tunnel work and it has\n"
                   "fetched the update information again, or with " C_HI "update keep" C_0 ".\n");
        return;
    }
    if (!HAVE_KEY) {
        con_printf("Updates are off: it was built without signing keys (see docs/updates.md).\n");
        return;
    }
    ssh_target_t t;
    if (!update_host(from, sizeof(from))) {
        con_printf("Where do updates come from? " C_HI "update from NAME" C_0 " (a saved host)\n");
        return;
    }
    if (!shell_target(from, &t)) return;

    manifest_t m;
    int way;
    const ssh_result_t r = fetch_manifest(&t, MANIFEST2, &s_file, &way);
    if (r != SSH_ENDED) {
        con_printf("No update information from %s.\n", from);
        if (r == SSH_FAILED) { // it was there, but had no such file for us
            con_printf("This version needs the file " C_HI "manifest2" C_0
                       " there: publish with the current\n"
                       "tools/publish.py. If this Tab5's key may run only one command on the\n"
                       "server, that needs a case for it (docs/updates.md).\n");
        }
        return;
    }
    if (!read_manifest(&s_file, &m)) {
        con_printf(C_ERR "The update is not signed with the right keys." C_0
                         " Not installing it.\n");
        return;
    }
    if (!version_newer(m.version, update_version())) {
        con_printf(strcmp(m.version, update_version()) ? "The one on offer is older (%s). Nothing to do.\n" : "That is the newest there is.\n", m.version);
        return;
    }
    con_printf("New version " C_HI "%s" C_0 ", %lu KB: %s\n", m.version, (unsigned long)m.size / 1024, m.note);
    const esp_partition_t *failed = esp_ota_get_last_invalid_partition(); // NULL: none
    esp_app_desc_t d;
    if (failed && esp_ota_get_partition_description(failed, &d) == ESP_OK && !strcmp(d.version, m.version)) {
        con_printf(C_ERR "This version was tried before, and did not stay." C_0 "\n");
    }
    if (yes("Install it and restart? (yes/no) ") && install(&t, &m, WAYS[way][IMAGE])) restart();
}
