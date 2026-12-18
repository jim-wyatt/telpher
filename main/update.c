/*
 * Installing a new version of this app over the network.
 *
 * The flash has two places for the app (partitions.csv). The running one
 * downloads the new one into the other place, checks it, and restarts:
 *
 *   fetch the manifest over SSH -> check its signature -> newer than us? ask
 *   -> fetch the image, straight into the other place -> check its hash
 *   -> restart into it "on trial" -> tunnel up? keep it : next restart goes back
 *
 * Who is trusted: only the key that signs updates, which stays on the computer
 * that builds them. The server merely stores two files. If someone took it
 * over, they could withhold an update, but not make us run anything: the
 * signature would be wrong, or the version not newer than the one we have.
 *
 * The trial is the bootloader's (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE): an
 * app that hasn't called esp_ota_mark_app_valid_cancel_rollback() by the time
 * of the next restart, whatever caused it, is not started again.
 */
#include "update.h"

#include <sodium.h>
#include <string.h>

#include "app.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "manifest.h"
#include "vault.h"
#include "vpn.h"

// The public half of your signing key, made by `tools/publish.py --key`. It is
// not in the repository: nobody should install what somebody else has signed
// just because they didn't choose. Without it this app installs no updates.
#if __has_include("update_key.h")
#include "update_key.h"
static const bool HAVE_KEY = true;
#else
static const uint8_t UPDATE_KEY[32];
static const bool HAVE_KEY = false;
#endif

static const char *TAG = "update";
static volatile bool s_trial;

const char *update_version(void) { return esp_app_get_description()->version; }
bool update_on_trial(void) { return s_trial; }

/* ---- The trial -------------------------------------------------------------- */
static bool keep(void)
{
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) s_trial = false;
    ESP_LOGI(TAG, "Keeping version %s: %s", update_version(), esp_err_to_name(err));
    return err == ESP_OK;
}

// What must work is what the next update needs: the console, Wi-Fi, the tunnel
// and our keys, so it waits for the passphrase. If those broke, only a USB
// cable would help. Ten good seconds in a row will do.
static void trial_task(void *arg)
{
    for (int good = 0; s_trial && good < 10; vTaskDelay(pdMS_TO_TICKS(1000))) {
        const vpn_state_t vpn = vpn_state();
        good = shell_running() && vault_state() != VAULT_LOCKED && net_info().state == NET_UP && (vpn == VPN_UP || vpn == VPN_NONE) ? good + 1 : 0;
    }
    if (s_trial) keep();
    vTaskDelete(NULL);
}

void update_start(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *here = esp_ota_get_running_partition();
    s_trial = esp_ota_get_state_partition(here, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
    ESP_LOGI(TAG, "Version %s in %s%s", update_version(), here->label, s_trial ? ", on trial" : "");
    if (s_trial) xTaskCreate(trial_task, "trial", 4096, NULL, 3, NULL);
}

/* ---- Download --------------------------------------------------------------- */
// Where to get the two files. The first way is for a server that lets our key
// do only certain things (see docs/updates.md); an ordinary account has `cat`.
static const struct { const char *manifest, *image; } WAYS[] = {
    {"cyberdeck-update manifest", "cyberdeck-update image"},
    {"cat cyberdeck/manifest", "cat cyberdeck/image"},
};

typedef struct { char text[MANIFEST_MAX]; size_t len; } small_file_t;

static bool take_manifest(void *ctx, const void *data, size_t n)
{
    small_file_t *f = ctx;
    if (n > sizeof(f->text) - f->len) return false;
    memcpy(f->text + f->len, data, n);
    f->len += n;
    return true;
}

typedef struct {
    esp_ota_handle_t ota;
    crypto_hash_sha256_state sha;
    uint32_t size, done;
    int shown;
    esp_err_t err;
} image_t;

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

/* ---- The command ------------------------------------------------------------- */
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

void cmd_update(int argc, char **argv)
{
    char from[110];
    if (argc == 3 && !strcmp(argv[1], "from")) {
        if (setting_set("cyberdeck", "update", argv[2])) con_printf("Updates come from %s.\n", argv[2]);
        return;
    }
    if (argc == 2 && !strcmp(argv[1], "keep")) {
        con_printf(!s_trial ? "This version isn't on trial.\n" : keep() ? "Keeping this version.\n" : C_ERR "That failed." C_0 "\n");
        return;
    }
    if (argc == 2 && !strcmp(argv[1], "back")) {
        if (!esp_ota_check_rollback_is_possible()) con_printf("There is no earlier version to go back to.\n");
        else if (yes("Go back to the version before this one? (yes/no) ")) {
            con_printf("Restarting...\n");
            vTaskDelay(pdMS_TO_TICKS(300));
            esp_ota_mark_app_invalid_rollback_and_reboot(); // returns only if it can't
            con_printf(C_ERR "That failed." C_0 "\n");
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
        con_printf("It is kept once the passphrase (if you set one), Wi-Fi and the tunnel work, or with " C_HI "update keep" C_0 ".\n");
        return;
    }
    if (!HAVE_KEY) {
        con_printf("Updates are off: it was built without a signing key (see docs/updates.md).\n");
        return;
    }
    ssh_target_t t;
    if (!setting_get("cyberdeck", "update", from, sizeof(from)) && !setting_get("cyberdeck", "auto", from, sizeof(from))) {
        con_printf("Where do updates come from? " C_HI "update from NAME" C_0 " (a saved host)\n");
        return;
    }
    if (!shell_target(from, &t)) return;

    static small_file_t file;
    manifest_t m;
    ssh_result_t r = SSH_FAILED;
    int way = -1;
    while (r == SSH_FAILED && way < 1) {
        file.len = 0;
        r = ssh_fetch(&t, WAYS[++way].manifest, take_manifest, &file);
    }
    if (r != SSH_ENDED) {
        con_printf("No update information from %s.\n", from);
        return;
    }
    if (!manifest_read(file.text, file.len, UPDATE_KEY, &m)) {
        con_printf(C_ERR "The update is not signed with the right key." C_0 " Not installing it.\n");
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
    if (yes("Install it and restart? (yes/no) ") && install(&t, &m, WAYS[way].image)) restart();
}
