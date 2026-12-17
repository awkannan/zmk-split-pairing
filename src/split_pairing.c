/*
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log.h>

#include <zmk/split_pairing.h>

LOG_MODULE_REGISTER(zmk_split_pairing, CONFIG_ZMK_LOG_LEVEL);

static bool hold_off_requested;

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) && IS_ENABLED(CONFIG_SETTINGS)

/* ZMK's central stores one address per peripheral slot under this subtree (see app/src/ble.c). */
#define PERIPHERAL_ADDRS_SUBTREE "ble/peripheral_addresses"
#define MAX_STORED_PERIPHERALS 8
#define HOLDOFF_SETTING "split_pairing/holdoff"

/*
 * Placeholder that fills ZMK's peripheral slots during the hold-off: a static
 * random address no real device has. ZMK's central then sees every slot as
 * taken and refuses all halves, without us touching ZMK's internals.
 */
static const bt_addr_le_t holdoff_addr = {
    .type = BT_ADDR_LE_RANDOM,
    .a = {.val = {0x00, 0xF0, 0x0F, 0x1D, 0x9E, 0xC5}}, /* C5:9E:1D:0F:F0:00 */
};

struct stored_peripheral {
    char key[8];
    bt_addr_le_t addr;
    bool addr_valid;
};

struct stored_peripherals {
    struct stored_peripheral entries[MAX_STORED_PERIPHERALS];
    size_t count;
};

static int collect_peripheral_cb(const char *key, size_t len, settings_read_cb read_cb,
                                 void *cb_arg, void *param) {
    struct stored_peripherals *found = param;

    if (!key || found->count >= ARRAY_SIZE(found->entries)) {
        return 0;
    }

    struct stored_peripheral *entry = &found->entries[found->count];
    if (strlen(key) >= sizeof(entry->key)) {
        return 0;
    }
    strcpy(entry->key, key);
    entry->addr_valid =
        len == sizeof(bt_addr_le_t) && read_cb(cb_arg, &entry->addr, sizeof(bt_addr_le_t)) ==
                                           sizeof(bt_addr_le_t);
    found->count++;
    return 0;
}

static void read_stored_peripherals(struct stored_peripherals *found) {
    /* Collect first, modify after: don't write to settings while iterating them. */
    int err = settings_load_subtree_direct(PERIPHERAL_ADDRS_SUBTREE, collect_peripheral_cb, found);
    if (err < 0) {
        LOG_ERR("Failed to read stored peripheral addresses (err %d)", err);
    }
}

static void delete_slot(const char *key) {
    char setting_name[sizeof(PERIPHERAL_ADDRS_SUBTREE) + 8 + 1];
    snprintf(setting_name, sizeof(setting_name), PERIPHERAL_ADDRS_SUBTREE "/%s", key);
    int err = settings_delete(setting_name);
    if (err < 0) {
        LOG_WRN("Failed to delete %s (err %d)", setting_name, err);
    }
}

static bool is_holdoff_addr(const struct stored_peripheral *entry) {
    return entry->addr_valid && bt_addr_le_cmp(&entry->addr, &holdoff_addr) == 0;
}

static void forget_partner(void) {
    struct stored_peripherals found = {0};
    read_stored_peripherals(&found);

    for (size_t i = 0; i < found.count; i++) {
        struct stored_peripheral *entry = &found.entries[i];

        /*
         * Never pass ANY/NONE to bt_unpair(): BT_ADDR_LE_ANY means "every bond",
         * which would also wipe the host (computer/phone) pairings.
         */
        if (entry->addr_valid && !is_holdoff_addr(entry) &&
            bt_addr_le_cmp(&entry->addr, BT_ADDR_LE_ANY) != 0 &&
            bt_addr_le_cmp(&entry->addr, BT_ADDR_LE_NONE) != 0) {
            char addr_str[BT_ADDR_LE_STR_LEN];
            bt_addr_le_to_str(&entry->addr, addr_str, sizeof(addr_str));
            LOG_INF("Forgetting split peripheral %s (slot %s)", addr_str, entry->key);

            int err = bt_unpair(BT_ID_DEFAULT, &entry->addr);
            if (err < 0) {
                LOG_WRN("bt_unpair failed for %s (err %d)", addr_str, err);
            }
        }

        delete_slot(entry->key);
    }

    if (found.count == 0) {
        LOG_INF("No stored split peripherals to forget");
    }

    if (hold_off_requested && CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS > 0) {
        LOG_INF("Refusing new halves for %d ms after reboot",
                CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS);
        for (int i = 0; i < CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS; i++) {
            char setting_name[sizeof(PERIPHERAL_ADDRS_SUBTREE) + 8 + 1];
            snprintf(setting_name, sizeof(setting_name), PERIPHERAL_ADDRS_SUBTREE "/%d", i);
            settings_save_one(setting_name, &holdoff_addr, sizeof(holdoff_addr));
        }
        uint8_t flag = 1;
        settings_save_one(HOLDOFF_SETTING, &flag, sizeof(flag));
    } else {
        /* A power-on forget during a hold-off ends it: pair right away. */
        settings_delete(HOLDOFF_SETTING);
    }
}

/* ---- hold-off after reboot */

static bool holdoff_active;

static void end_holdoff(struct k_work *work) {
    struct stored_peripherals found = {0};
    read_stored_peripherals(&found);

    for (size_t i = 0; i < found.count; i++) {
        if (is_holdoff_addr(&found.entries[i])) {
            delete_slot(found.entries[i].key);
        }
    }
    settings_delete(HOLDOFF_SETTING);

    /* ZMK only reloads its peripheral slots at boot. */
    LOG_INF("Hold-off over, rebooting to pair with a new half");
    k_sleep(K_MSEC(50));
    sys_reboot(SYS_REBOOT_COLD);
}

static K_WORK_DELAYABLE_DEFINE(end_holdoff_work, end_holdoff);

static int holdoff_settings_set(const char *name, size_t len, settings_read_cb read_cb,
                                void *cb_arg) {
    if (settings_name_steq(name, "holdoff", NULL)) {
        holdoff_active = true;
    }
    return 0;
}

static int holdoff_settings_commit(void) {
    if (holdoff_active && !k_work_delayable_is_pending(&end_holdoff_work)) {
        /*
         * The timer restarts on every boot, so power-cycling during the
         * hold-off doesn't end it early.
         */
        LOG_INF("Refusing new halves for %d ms", CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS);
        k_work_schedule(&end_holdoff_work, K_MSEC(CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS));
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(zmk_split_pairing, "split_pairing", NULL, holdoff_settings_set,
                               holdoff_settings_commit, NULL);

bool zmk_split_pairing_is_holding_off(void) { return holdoff_active; }

#define REBOOT_DELAY_MS CONFIG_ZMK_SPLIT_PAIRING_CENTRAL_REBOOT_DELAY_MS

#elif IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

/* Without settings nothing is persisted: the reboot alone clears ZMK's in-RAM pairing state. */
static void forget_partner(void) {}

bool zmk_split_pairing_is_holding_off(void) { return false; }

#define REBOOT_DELAY_MS CONFIG_ZMK_SPLIT_PAIRING_CENTRAL_REBOOT_DELAY_MS

#else /* peripheral */

static void forget_partner(void) {
    /* A split peripheral's only bond is with its central. */
    LOG_INF("Forgetting split central");
    int err = bt_unpair(BT_ID_DEFAULT, NULL);
    if (err < 0) {
        LOG_ERR("bt_unpair failed (err %d)", err);
    }
}

bool zmk_split_pairing_is_holding_off(void) { return false; }

#define REBOOT_DELAY_MS CONFIG_ZMK_SPLIT_PAIRING_PERIPHERAL_REBOOT_DELAY_MS

#endif

#if IS_ENABLED(CONFIG_ZMK_SPLIT_PAIRING_LOG_BONDS)
static void log_bond(const struct bt_bond_info *info, void *user_data) {
    char addr_str[BT_ADDR_LE_STR_LEN];
    bt_addr_le_to_str(&info->addr, addr_str, sizeof(addr_str));
    LOG_INF("Stored bond: %s", addr_str);
    (*(int *)user_data)++;
}

static void log_bonds(const char *when) {
    int count = 0;
    bt_foreach_bond(BT_ID_DEFAULT, log_bond, &count);
    LOG_INF("%d stored bond(s) %s", count, when);
}

static void log_bonds_at_boot(struct k_work *work) { log_bonds("at boot"); }

static K_WORK_DELAYABLE_DEFINE(log_bonds_work, log_bonds_at_boot);

static int log_bonds_init(void) {
    /* Bonds are loaded by ZMK's settings_load() during startup; check after it. */
    k_work_schedule(&log_bonds_work, K_MSEC(1000));
    return 0;
}

SYS_INIT(log_bonds_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
#else
static inline void log_bonds(const char *when) {}
#endif

static void forget_and_reboot(struct k_work *work) {
    log_bonds("before forget");
    forget_partner();
    log_bonds("after forget");

    /*
     * ZMK's in-RAM copy of the pairing state is private to ZMK; a reboot reloads
     * it from the (now cleared) settings. Give logs a moment to flush.
     */
    LOG_INF("Split pairing forgotten, rebooting");
    k_sleep(K_MSEC(50));
    sys_reboot(SYS_REBOOT_COLD);
}

static K_WORK_DELAYABLE_DEFINE(forget_work, forget_and_reboot);
static atomic_t scheduled = ATOMIC_INIT(0);

int zmk_split_pairing_forget(bool hold_off) {
    if (!atomic_cas(&scheduled, 0, 1)) {
        return -EALREADY;
    }

    hold_off_requested = hold_off;
    LOG_INF("Forgetting split pairing in %d ms", REBOOT_DELAY_MS);
    k_work_schedule(&forget_work, K_MSEC(REBOOT_DELAY_MS));
    return 0;
}
