/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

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
 * @return 0 if scheduled, -EALREADY if already scheduled.
 */
int zmk_split_pairing_forget(void);
