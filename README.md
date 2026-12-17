# zmk-split-pairing

Re-pair the halves of a ZMK Bluetooth split keyboard **without reflashing**.

Stock ZMK locks a split's halves to each other the first time they pair:

- the central (usually the left half) saves the peripheral's address and ignores every other half;
- the peripheral only sends *directed* advertising to its saved central, so a new central never sees it;
- `&bt BT_CLR` / `BT_CLR_ALL` only clear host (computer/phone) pairings.

So swapping a half, or recovering from halves that got out of sync, means flashing
`settings_reset` to both halves and then the normal firmware again. This module adds two runtime ways
to do it instead. Host pairings and BT profiles are never touched.

| Trigger | Where | Use it when |
| --- | --- | --- |
| `&split_forget` key | keymap (runs on every connected half) | the halves are connected, or the central is fine and a **new peripheral** is coming |
| Hold keys at power-on | devicetree node, per half | a half can't reach its partner, e.g. a **new central**: the old peripheral can't be reached through the keymap |

Each half forgets its partner, then reboots and comes back ready to pair: the central accepts the first
unpaired half it sees, and the peripheral advertises as unpaired.

## Setup

`config/west.yml`:

```yaml
  remotes:
    - name: awkannan
      url-base: https://github.com/awkannan
  projects:
    - name: zmk-split-pairing
      remote: awkannan
      revision: main   # pin a tag/SHA for releases
```

### `&split_forget` key

```dts
#include <behaviors/split_pairing.dtsi>

/* e.g. on a function layer, next to &bt BT_CLR */
&split_forget
```

`&split_forget` is a *global* behavior: the central forwards the press to every connected peripheral,
waits `CONFIG_ZMK_SPLIT_PAIRING_CENTRAL_REBOOT_DELAY_MS` (default 500 ms) so the forward gets through,
then forgets its own side. Pressed with no peripheral connected, only the central forgets.
It fires on press, so put it on a layer (or behind a hold-tap) to avoid accidents.

### Hold keys at power-on

Add to each half's devicetree (board `.dts` or shield `.overlay`), using keymap positions of keys
**physically on that half**:

```dts
/ {
    split_pairing_boot_reset {
        compatible = "zmk,split-pairing-boot-reset";
        key-positions = <15 30>;   /* all must be held */
        boot-window-ms = <5000>;   /* pressed within this long after boot (default 5000) */
        hold-time-ms = <3000>;     /* and held this long (default 3000) */
    };
};
```

Waking from deep sleep is also a boot, so pick a combo nobody holds by accident when waking the board.

### Recipes

- **New right half:** press `&split_forget` (or hold the left half's boot combo), then power on the new right half.
- **New left half:** hold the old right half's boot combo while switching it on, then power on the new left half.
- **Halves out of sync:** press `&split_forget` if they still connect; otherwise do the boot combo on both halves.

## Config

| Kconfig | Default | |
| --- | --- | --- |
| `CONFIG_ZMK_SPLIT_PAIRING_CENTRAL_REBOOT_DELAY_MS` | 500 | central's wait before forgetting, so the forwarded press reaches peripherals |
| `CONFIG_ZMK_SPLIT_PAIRING_PERIPHERAL_REBOOT_DELAY_MS` | 50 | |
| `CONFIG_ZMK_SPLIT_PAIRING_LOG_BONDS` | n | log stored bonds at boot and around a forget (debugging over USB logging) |

The module enables itself when the keymap uses `&split_forget` or a `zmk,split-pairing-boot-reset`
node exists, on BLE split builds only.

## Known limits

- An unpaired central pairs with the **first** unpaired ZMK half it hears (stock ZMK behaves the same).
  With several keyboards around, power on only the halves you mean to pair.
- No visual feedback yet beyond the reboot; pairing indicators are planned separately.

## How it works

Only public Zephyr/ZMK interfaces, no ZMK fork:

- **Central:** reads ZMK's saved peripheral addresses (`ble/peripheral_addresses/*`), calls
  `bt_unpair()` for exactly those addresses, deletes the settings entries, reboots. (ZMK keeps a RAM
  copy of the addresses; the reboot reloads it from the now empty settings.)
- **Peripheral:** `bt_unpair()` for its only bond (the central), reboots; with no bond it advertises
  as unpaired again.

## Tests

`tests/bsim/run.sh` runs real central/peripheral firmware on [BabbleSim](https://babblesim.github.io/)
(Zephyr's simulated BLE radio). Each reboot starts a new simulation phase; flash is kept in files between
phases, like a real reboot. Covered:

- baselines: without this module a paired central refuses a new half, and a paired half ignores a new central;
- `&split_forget` → both halves forget → a **new** half pairs; the **same** halves re-pair (and keep their BLE identity);
- a host pairing survives `&split_forget` (only the half's bond is removed);
- the boot-hold combo lets a **new central** pair with the old peripheral; a too-short hold does nothing.

Setup (once): BabbleSim needs 32-bit toolchain support (`sudo apt install gcc-multilib g++-multilib`).
Fetch the `babblesim_*` projects listed in `zephyr/west.yml` into `<zmk>/tools/bsim` at their pinned
revisions, then:

```sh
cd <zmk>/tools/bsim && ln -s components/common/Makefile Makefile
BSIM_OUT_PATH=$PWD BSIM_COMPONENTS_PATH=$PWD/components make everything -j8
```

Run (needs a ZMK checkout at `../zmk`, or set `ZMK_APP`):

```sh
BSIM_OUT_PATH=<zmk>/tools/bsim tests/bsim/run.sh            # all tests
BSIM_OUT_PATH=<zmk>/tools/bsim tests/bsim/run.sh host_bond_survives
```

Logs end up in `build/bsim/work/<test>/`. Test builds turn on
`CONFIG_ZMK_SPLIT_PAIRING_BSIM_TEST_SUPPORT` (`tests/bsim/support/`), which makes the simulated
nRF52 act like hardware: a reboot takes only that device off the radio, and its BLE identity comes from
FICR.
