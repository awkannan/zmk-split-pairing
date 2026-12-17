/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>

/**
 * Forget the other half (or halves) of the split, then reboot.
 *
 * Central: unpairs and deletes every stored split peripheral address. Host
 * (computer/phone) pairings and BT profiles are left alone.
 * Peripheral: unpairs its central. After the reboot it advertises as unpaired.
 *
 * The work is deferred (see CONFIG_ZMK_SPLIT_PAIRING_*_REBOOT_DELAY_MS) and only
 * scheduled once; later calls before the reboot are ignored.
 *
 * @param hold_off Central only: after the reboot, refuse every half for
 *        CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS before pairing again, so the
 *        user has time to switch off a half that is being replaced. Used by
 *        &split_forget (pressed while the old half is necessarily on).
 * @return 0 if scheduled, -EALREADY if already scheduled.
 */
int zmk_split_pairing_forget(bool hold_off);

/**
 * @return true while the central is refusing new halves after a &split_forget
 *         (see CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS). Always false on peripherals.
 */
bool zmk_split_pairing_is_holding_off(void);
