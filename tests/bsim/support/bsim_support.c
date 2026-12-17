/*
 * SPDX-License-Identifier: MIT
 *
 * Test-only shims that make the nrf52_bsim simulated chip behave like a real
 * nRF52 for the split-pairing tests.
 */

#include <zephyr/init.h>
#include <zephyr/sys/reboot.h>
#include <posix_board_if.h>
#include <nrfx.h>

/* From nrf_hw_models NRF_HWLowL.h (not on the app include path). */
void hwll_disconnect_phy(void);

/*
 * sys_reboot() exits the device process, and the default exit path asks the
 * radio simulator to end the simulation for every device. A real reboot only
 * takes one half offline: leave the simulated radio first, then exit. The test
 * runner restarts the device (same flash file) in its next phase.
 */
void sys_arch_reboot(int type) {
    ARG_UNUSED(type);
    hwll_disconnect_phy();
    posix_exit(0);
}

/*
 * A real nRF52 has a factory-programmed random static address in FICR, so a
 * half's BLE identity never changes. The simulated FICR holds a (seeded) random
 * value but doesn't flag it as a static address, so Zephyr would instead
 * generate a new identity at boot. Flag it, so identities are stable like on
 * hardware.
 */
static int bsim_static_identity(void) {
    ((NRF_FICR_Type *)NRF_FICR)->DEVICEADDRTYPE |= 0x01;
    return 0;
}

SYS_INIT(bsim_static_identity, PRE_KERNEL_1, 0);
