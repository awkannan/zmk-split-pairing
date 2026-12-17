/*
 * SPDX-License-Identifier: MIT
 *
 * Forget the split pairing when configured keys on this half are held right
 * after power-on. Needed on a peripheral whose old central is gone: it only
 * sends directed advertising to that central, and the keymap (which runs on
 * the central) can't reach it.
 */

#define DT_DRV_COMPAT zmk_split_pairing_boot_reset

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/split_pairing.h>

LOG_MODULE_DECLARE(zmk_split_pairing, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
             "Only one zmk,split-pairing-boot-reset node is supported");

#define NODE DT_INST(0, DT_DRV_COMPAT)

static const uint32_t key_positions[] = DT_PROP(NODE, key_positions);
BUILD_ASSERT(ARRAY_SIZE(key_positions) <= 8, "At most 8 key-positions are supported");

#define ALL_HELD BIT_MASK(ARRAY_SIZE(key_positions))
#define BOOT_WINDOW_MS DT_PROP(NODE, boot_window_ms)
#define HOLD_TIME_MS DT_PROP(NODE, hold_time_ms)

static uint8_t held;
static bool window_closed;

static void hold_complete(struct k_work *work) {
    if (held == ALL_HELD) {
        LOG_INF("Boot reset keys held for %d ms", HOLD_TIME_MS);
        /* Done at power-on, when the user controls which halves are on: no hold-off. */
        zmk_split_pairing_forget(false);
    }
}

static K_WORK_DELAYABLE_DEFINE(hold_work, hold_complete);

static int boot_reset_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (!ev || window_closed) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    /* Only keys physically on this half (on a central, ignore peripheral keys). */
    if (ev->source != ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    for (size_t i = 0; i < ARRAY_SIZE(key_positions); i++) {
        if (key_positions[i] != ev->position) {
            continue;
        }

        if (ev->state) {
            held |= BIT(i);
        } else {
            held &= ~BIT(i);
        }
    }

    if (held == ALL_HELD) {
        if (k_uptime_get() <= BOOT_WINDOW_MS) {
            k_work_schedule(&hold_work, K_MSEC(HOLD_TIME_MS));
        }
    } else {
        k_work_cancel_delayable(&hold_work);
        if (k_uptime_get() > BOOT_WINDOW_MS) {
            /* Once past the window with the combo not held, stop watching for good. */
            window_closed = true;
        }
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(split_pairing_boot_reset, boot_reset_listener);
ZMK_SUBSCRIPTION(split_pairing_boot_reset, zmk_position_state_changed);

#endif
