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

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) && IS_ENABLED(CONFIG_SETTINGS)

/* ZMK's central stores one address per peripheral slot under this subtree (see app/src/ble.c). */
#define PERIPHERAL_ADDRS_SUBTREE "ble/peripheral_addresses"
#define MAX_STORED_PERIPHERALS 8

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

static void forget_partner(void) {
    struct stored_peripherals found = {0};

    /* Collect first, modify after: don't write to settings while iterating them. */
    int err = settings_load_subtree_direct(PERIPHERAL_ADDRS_SUBTREE, collect_peripheral_cb, &found);
    if (err < 0) {
        LOG_ERR("Failed to read stored peripheral addresses (err %d)", err);
    }

    for (size_t i = 0; i < found.count; i++) {
        struct stored_peripheral *entry = &found.entries[i];

        /*
         * Never pass ANY/NONE to bt_unpair(): BT_ADDR_LE_ANY means "every bond",
         * which would also wipe the host (computer/phone) pairings.
         */
        if (entry->addr_valid && bt_addr_le_cmp(&entry->addr, BT_ADDR_LE_ANY) != 0 &&
            bt_addr_le_cmp(&entry->addr, BT_ADDR_LE_NONE) != 0) {
            char addr_str[BT_ADDR_LE_STR_LEN];
            bt_addr_le_to_str(&entry->addr, addr_str, sizeof(addr_str));
            LOG_INF("Forgetting split peripheral %s (slot %s)", addr_str, entry->key);

            err = bt_unpair(BT_ID_DEFAULT, &entry->addr);
            if (err < 0) {
                LOG_WRN("bt_unpair failed for %s (err %d)", addr_str, err);
            }
        }

        char setting_name[sizeof(PERIPHERAL_ADDRS_SUBTREE) + sizeof(entry->key) + 1];
        snprintf(setting_name, sizeof(setting_name), PERIPHERAL_ADDRS_SUBTREE "/%s", entry->key);
        err = settings_delete(setting_name);
        if (err < 0) {
            LOG_WRN("Failed to delete %s (err %d)", setting_name, err);
        }
    }

    if (found.count == 0) {
        LOG_INF("No stored split peripherals to forget");
    }
}

#define REBOOT_DELAY_MS CONFIG_ZMK_SPLIT_PAIRING_CENTRAL_REBOOT_DELAY_MS

#elif IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

/* Without settings nothing is persisted: the reboot alone clears ZMK's in-RAM pairing state. */
static void forget_partner(void) {}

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

int zmk_split_pairing_forget(void) {
    if (!atomic_cas(&scheduled, 0, 1)) {
        return -EALREADY;
    }

    LOG_INF("Forgetting split pairing in %d ms", REBOOT_DELAY_MS);
    k_work_schedule(&forget_work, K_MSEC(REBOOT_DELAY_MS));
    return 0;
}
