# Design notes

Why zmk-split-pairing works the way it does. For setup and usage, see the [README](../README.md).

## The problem: how stock ZMK pairs split halves

A ZMK BLE split has one **central** (usually the left half, the one that talks to the computer) and one
or more **peripherals**. They pair with each other once, and from then on each half is locked to the
other in three places:

1. **The central saves the peripheral's address.** The first time it connects to a half, it saves that
   half's address in a settings slot (`ble/peripheral_addresses/<n>`, see ZMK's `app/src/ble.c`). From
   then on it only connects to that address: any other half gets "Unable to reserve peripheral slot"
   and is ignored. It also keeps the Bluetooth encryption key (bond) for that half.
2. **The peripheral only advertises to its saved central.** Once bonded, it uses *directed* advertising
   aimed at its central's address (`app/src/split/bluetooth/peripheral.c`). The radio filters directed
   advertising meant for someone else, so a new central can't even see it.
3. **Nothing clears either at runtime.** `&bt BT_CLR` / `BT_CLR_ALL` only clear the host (computer/phone)
   profile pairings. The split's address and bonds are only cleared by building with
   `CONFIG_ZMK_BLE_CLEAR_BONDS_ON_START` (the `settings_reset` firmware). That wipes *every* bond,
   including the hosts.

So today, swapping a half, or recovering when one half lost its pairing, means flashing `settings_reset`
onto both halves, then the normal firmware again, then re-pairing every computer. That's the barrier
for people who aren't comfortable flashing firmware.

## Requirements this design follows

### Both halves have to forget

If only one half forgets, the other still has the old bond, and the halves end up worse off:

- **Only the central forgets:** the old peripheral still advertises directly at the central, so the
  central connects to it again. Then pairing fails: the peripheral still holds the old key and refuses
  the new pairing. The central has already saved the old peripheral's address in its slot, so it now
  refuses every other half too. It's stuck. The `central_only_forget_race` test reproduces this.
- **Only the peripheral forgets:** the central still holds the old address and key; the peripheral comes
  back with no key. The same mismatch, from the other side.

That's why `&split_forget` is a *global* behavior: one key press reaches every connected half.

### A peripheral needs a trigger of its own

ZMK runs the keymap on the central only. A key press on the peripheral is sent to the central and handled
there. A behavior that should run *on* a peripheral is sent back to it over the split connection. So
when the halves aren't connected, a peripheral can't run any keymap behavior, and that is exactly the
situation where re-pairing is needed. Example: a new central, where the old peripheral only advertises
to the old one.

Hence the **power-on combo** (`zmk,split-pairing-boot-reset`). Each half watches its own keys right after
boot: if the configured keys are held long enough, it forgets. It is a devicetree node per half, not part
of the shared keymap. A half only sees its own keys, so a combo listed in the keymap could span both
halves and never complete.

### Host pairings must survive

The central forgets with `bt_unpair()` for exactly the addresses ZMK saved for its peripherals, never
`bt_unpair(BT_ADDR_LE_ANY)`, which would remove every bond. Entries holding ANY/NONE are skipped for the
same reason. A peripheral has no host pairings, so it can safely unpair everything. The
`host_bond_survives` test checks that the computer's bond is still there afterwards.

## How it's built

### A module, not a ZMK change

Everything uses public Zephyr and ZMK interfaces: the `settings` API (the same keys ZMK itself reads),
`bt_unpair()`, `bt_foreach_bond()`, ZMK behaviors and events, and `sys_reboot()`. There's no ZMK fork to
maintain. If ZMK ever gains this upstream, the module can simply be dropped.

### Forget, then reboot

ZMK keeps its saved peripheral addresses in a private in-memory array, loaded from settings at boot. A
module can't change that array, so after editing the settings the half reboots, and ZMK loads the new
(empty) state. From the user's side that's a short blink. If ZMK ever offers an API for this, the reboot
could go.

### Order of a `&split_forget` press

Global behaviors are sent to the peripherals first, then run on the central. Forgetting drops the
connection, so the central waits `CONFIG_ZMK_SPLIT_PAIRING_CENTRAL_REBOOT_DELAY_MS` (500 ms) before
forgetting, so the forwarded press reaches every peripheral. A peripheral acts on it almost at once
(50 ms), since nothing is waiting on it.

### Hold-off after `&split_forget`

`&split_forget` can only reach the other half while the halves are connected, so the old half is always
on when it fires. Both halves reboot unpaired, and the central would pair with the first unpaired half it
hears, usually that same old half. Fine for re-pairing the same halves; wrong when replacing one.

So after `&split_forget` the central refuses every half for `CONFIG_ZMK_SPLIT_PAIRING_FORGET_HOLDOFF_MS`
(15 s), giving the user time to switch off a half being replaced. To do that without ZMK internals, the
central fills its peripheral slots with a placeholder address no device has (`C5:9E:1D:0F:F0:00`) and saves a
`split_pairing/holdoff` flag. To ZMK every slot looks taken, so it refuses everyone. When the timer ends,
the module removes the placeholders and the flag and reboots, and the central pairs normally. The flag is
saved, so a power cycle during the hold-off restarts the timer instead of skipping it.
`zmk_split_pairing_is_holding_off()` exposes the state for pairing indicators.

The **power-on combo doesn't hold off.** It's used while powering halves on, so the user already controls
which halves are on, and waiting would just slow down the normal case.

### Short behavior node name

ZMK sends a behavior to peripherals by its devicetree node name, truncated to 8 characters. A node named
`split_forget` arrived at the peripheral as `split_fo`, which doesn't exist. The simulator caught this. The
node is therefore `z_sp_fgt` (like ZMK's own `z_so_off` for `&soft_off`); the keymap label stays
`&split_forget`.

## Alternatives considered

- **A "local" forget** (each half only forgets itself; press a key on each half): fails in two ways. A
  disconnected peripheral can't run keymap behaviors at all, and a one-sided forget leads to the stuck
  state described above. Tested in the simulator.
- **Two modes, "re-pair" vs "replace"**, where replace makes the central refuse the old half by address:
  works, but users have to understand two keys. The time-based hold-off covers both cases with one key.
- **Peripheral falls back to normal advertising after some time without its central:** weakens the
  pairing (any central could then grab it), and the old central would still refuse it.
- **Changing ZMK directly** (expose a "clear split bonds" API): cleaner, without reboots, but it means
  keeping a ZMK fork, or upstreaming first. The module gets the behavior now, and the logic could
  move upstream later.

## Known limits

- An unpaired central pairs with the **first** unpaired ZMK half it hears, as stock ZMK does. With
  several keyboards nearby, only the halves being paired should be on.
- If the central forgets while the old, still paired peripheral is on (e.g. using only the left half's
  combo), they end up in the stuck state above. The recipes avoid it: the old half is off, or both halves
  forget.
- No visual feedback yet beyond the reboot; the hold-off in particular is invisible. Pairing indicators
  (e.g. LED patterns for "advertising to a host", "looking for the other half", "holding off") are the
  planned next step, using `zmk_split_pairing_is_holding_off()` and ZMK's split connection status.

## Testing approach

Pairing can't be checked with unit tests: it needs two firmware images exchanging real BLE traffic and
surviving reboots. `tests/bsim/run.sh` runs the actual central and peripheral firmware on BabbleSim
(Zephyr's simulated BLE radio). A reboot ends a device's process there, so each test is a series of
simulation phases with each device's flash kept in a file, much like a real reboot keeps flash.
Test-only shims (`tests/bsim/support/`) make the simulated chip act like hardware: a reboot takes
only that device off the radio, and its BLE identity comes from FICR, so a half keeps its address
across reboots. The suite starts with two baseline tests showing the stock behavior this module
changes.
