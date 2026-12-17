#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# End-to-end tests for zmk-split-pairing on BabbleSim: real ZMK central and
# peripheral firmware, running as Linux processes on a simulated BLE radio.
#
# A "reboot" (sys_reboot) ends a device's process in the simulator, so each
# test is a series of phases (separate simulations). Every simulated device
# keeps its flash in a file, so pairing state carries over between phases
# exactly as it would across a real reboot.
#
# Usage:  BSIM_OUT_PATH=<zmk>/tools/bsim tests/bsim/run.sh [test-name...]
# Env:    ZMK_APP (default: ../zmk/app next to this repo), KEEP=1 to keep work dirs.

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODULE="$(cd "$HERE/../.." && pwd)"
ZMK_APP="${ZMK_APP:-$(cd "$MODULE/../zmk/app" && pwd)}"
: "${BSIM_OUT_PATH:?set BSIM_OUT_PATH to your BabbleSim install (e.g. <zmk>/tools/bsim)}"
export BSIM_COMPONENTS_PATH="${BSIM_COMPONENTS_PATH:-$BSIM_OUT_PATH/components}"

BUILD="${BUILD:-$MODULE/build/bsim}"
WORK_ROOT="$BUILD/work"
BIN="$BSIM_OUT_PATH/bin"
SIM_SECONDS="${SIM_SECONDS:-12}"

# Random seeds give each simulated chip its own factory BLE address, so a
# different seed = a different physical half.
SEED_C1=101 SEED_C2=102 SEED_P1=201 SEED_P2=202 SEED_HOST=301

fails=0

log() { printf '%s\n' "$*"; }

# ---------------------------------------------------------------- builds

build_fw() { # name role overlay
    local name=$1 role=$2 overlay=$3 extra=()
    [ "$role" = central ] && extra+=(-DCONFIG_ZMK_SPLIT_ROLE_CENTRAL=y)
    log "building $name"
    if ! (cd "$ZMK_APP" && west build -p auto -s "$ZMK_APP" -d "$BUILD/fw_$name" -b nrf52_bsim//zmk_test_mock -- \
        -DZMK_CONFIG="$HERE/config" -DZMK_EXTRA_MODULES="$MODULE" \
        -DEXTRA_DTC_OVERLAY_FILE="$HERE/overlays/$overlay.overlay" "${extra[@]}" \
        ) >"$BUILD/fw_$name.log" 2>&1; then
        log "BUILD FAILED: $name (see $BUILD/fw_$name.log)"
        exit 1
    fi
    cp "$BUILD/fw_$name/zephyr/zmk.exe" "$BIN/zsp_$name.exe"
}

build_host() {
    log "building host"
    if ! (cd "$ZMK_APP" && west build -p auto -s "$ZMK_APP/tests/ble/central" -d "$BUILD/host" -b nrf52_bsim) \
        >"$BUILD/host.log" 2>&1; then
        log "BUILD FAILED: host (see $BUILD/host.log)"
        exit 1
    fi
    cp "$BUILD/host/zephyr/zephyr.exe" "$BIN/zsp_host.exe"
}

# ---------------------------------------------------------------- simulation

# phase <label> <device>...   device = "<exe>:<seed>:<flash-name>" (flash-name "-" = none)
phase() {
    local label=$1; shift
    local sim="zsp_${TEST}_${label}" i=0 pids=()
    log "  phase $label: $*"
    (
        cd "$BIN" || exit 1
        for dev in "$@"; do
            IFS=: read -r exe seed flash <<<"$dev"
            local args=(-s="$sim" -d=$i -rs="$seed")
            [ "$flash" != "-" ] && args+=(-flash="$WORK/$flash.bin")
            "./zsp_$exe.exe" "${args[@]}" >"$WORK/${label}_d${i}_${exe}.log" 2>&1 &
            i=$((i + 1))
        done
        ./bs_2G4_phy_v1 -s="$sim" -D=$i -sim_length="${SIM_SECONDS}e6" >"$WORK/${label}_phy.log" 2>&1
        wait
    )
}

devlog() { cat "$WORK/$1"_d"$2"_*.log; }

expect() { # description phase dev pattern
    if devlog "$2" "$3" | grep -Eq -- "$4"; then
        log "    ok:   $1"
    else
        log "    FAIL: $1   (no /$4/ in $(ls "$WORK/$2"_d"$3"_*.log))"
        fails=$((fails + 1))
    fi
}

expect_not() { # description phase dev pattern
    if devlog "$2" "$3" | grep -Eq -- "$4"; then
        log "    FAIL: $1   (found /$4/ in $(ls "$WORK/$2"_d"$3"_*.log))"
        fails=$((fails + 1))
    else
        log "    ok:   $1"
    fi
}

identity() { # phase dev -> the device's BLE identity address
    devlog "$1" "$2" | grep -oE 'Identity: [0-9A-F:]{17}' | head -1 | cut -d' ' -f2
}


start_test() {
    TEST=$1
    WORK="$WORK_ROOT/$TEST"
    rm -rf "$WORK" && mkdir -p "$WORK"
    log ""
    log "== $TEST"
}

# ---------------------------------------------------------------- tests

# The problem today: once paired, a central ignores any other right half.
test_baseline_central_rejects_new_half() {
    start_test baseline_central_rejects_new_half
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    local p1; p1=$(identity 1 1)
    expect "C1 pairs with P1 ($p1)" 1 0 "Storing peripheral $p1"
    expect "P1 is secured" 1 1 "Security changed: .* level 2"

    phase 2 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P2:p2
    local p2; p2=$(identity 2 1)
    expect "C1 refuses new half P2 ($p2)" 2 0 "Unable to reserve peripheral slot"
    expect_not "P2 never pairs" 2 1 "Security changed: .* level 2"
}

# The problem today: once paired, a right half only talks to its old central.
test_baseline_half_ignores_new_central() {
    start_test baseline_half_ignores_new_central
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "P1 pairs with C1" 1 1 "Security changed: .* level 2"

    phase 2 central_idle:$SEED_C2:c2 peripheral_idle:$SEED_P1:p1
    expect_not "new central C2 never pairs P1" 2 0 "Storing peripheral"
    expect_not "P1 never pairs C2" 2 1 "Security changed: .* level 2"
}

# &split_forget pressed while connected: both halves forget. The old half is still
# on, so the central must refuse it during the hold-off; once the old half is
# switched off, a new right half pairs.
test_keymap_forget_then_new_half() {
    start_test keymap_forget_then_new_half
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    local p1; p1=$(identity 1 1)
    expect "C1 pairs with P1" 1 0 "Storing peripheral $p1"

    phase 2 central_press_forget:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "C1 forgets P1" 2 0 "Forgetting split peripheral $p1"
    expect "C1 sets up the hold-off" 2 0 "Refusing new halves for 5000 ms after reboot"
    expect "C1 reboots" 2 0 "Split pairing forgotten, rebooting"
    expect "P1 got the forwarded press and forgets C1" 2 1 "Forgetting split central"
    expect "P1 reboots" 2 1 "Split pairing forgotten, rebooting"

    # Old half still on and now unpaired: the hold-off must keep it out.
    phase 3 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "C1 is holding off" 3 0 "Refusing new halves for 5000 ms"
    expect "C1 refuses the old half while holding off" 3 0 "Unable to reserve peripheral slot"
    expect_not "C1 does not pair with P1" 3 0 "Storing peripheral $p1"
    expect "C1 ends the hold-off and reboots" 3 0 "Hold-off over, rebooting"

    # Old half switched off, new half on.
    phase 4 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P2:p2
    local p2; p2=$(identity 4 1)
    expect_not "C1 no longer holding off" 4 0 "Refusing new halves"
    expect "C1 pairs with new half P2 ($p2)" 4 0 "Storing peripheral $p2"
    expect "P2 is secured" 4 1 "Security changed: .* level 2"
}

# Re-sync: after &split_forget and the hold-off, the SAME two halves pair again.
test_keymap_forget_then_same_half() {
    start_test keymap_forget_then_same_half
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    local p1; p1=$(identity 1 1)
    phase 2 central_press_forget:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "P1 forgets C1" 2 1 "Forgetting split central"
    phase 3 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "C1 holds off, then reboots" 3 0 "Hold-off over, rebooting"
    phase 4 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "P1 kept its BLE identity across the forget" 4 1 "Identity: $p1"
    expect "C1 re-pairs with P1" 4 0 "Storing peripheral $p1"
    expect "P1 is secured" 4 1 "Security changed: .* level 2"
}

# Power-cycling the central during the hold-off doesn't end it early.
test_holdoff_survives_power_cycle() {
    start_test holdoff_survives_power_cycle
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    phase 2 central_press_forget:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    SIM_SECONDS=3 phase 3 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P2:p2
    expect "C1 holding off" 3 0 "Refusing new halves for 5000 ms"
    expect_not "C1 switched off before the hold-off ended" 3 0 "Hold-off over"
    phase 4 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P2:p2
    local p2; p2=$(identity 4 1)
    expect "C1 still holding off after power-on" 4 0 "Refusing new halves for 5000 ms"
    expect_not "and refuses P2 meanwhile" 4 0 "Storing peripheral $p2"
    expect "then ends the hold-off" 4 0 "Hold-off over, rebooting"
    phase 5 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P2:p2
    expect "C1 pairs with P2" 5 0 "Storing peripheral $p2"
}

# Left half's boot combo (old right half off): pairs a new right half right away, no hold-off.
test_central_boot_hold_then_new_half() {
    start_test central_boot_hold_then_new_half
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    local p1; p1=$(identity 1 1)
    phase 2 central_boot_hold:$SEED_C1:c1
    expect "C1 sees boot combo held" 2 0 "Boot reset keys held"
    expect "C1 forgets P1" 2 0 "Forgetting split peripheral $p1"
    expect_not "no hold-off for boot combo" 2 0 "Refusing new halves"
    phase 3 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P2:p2
    local p2; p2=$(identity 3 1)
    expect_not "C1 not holding off" 3 0 "Refusing new halves"
    expect "C1 pairs with new half P2 right away" 3 0 "Storing peripheral $p2"
    expect "P2 is secured" 3 1 "Security changed: .* level 2"
}

# Forgetting the split must keep the computer/phone pairing.
test_host_bond_survives() {
    start_test host_bond_survives
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1 host:$SEED_HOST:-
    local p1; p1=$(identity 1 1)
    phase 2 central_press_forget:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "C1 had 2 bonds (host + P1) before" 2 0 "2 stored bond\(s\) before forget"
    expect "C1 has 1 bond after" 2 0 "1 stored bond\(s\) after forget"

    phase 3 central_idle:$SEED_C1:c1
    expect "after reboot C1 still has exactly 1 bond" 3 0 "1 stored bond\(s\) at boot"
    expect "(and is holding off)" 3 0 "Refusing new halves"
    expect_not "and it is not P1" 3 0 "Stored bond: $p1"
}

# Swap the LEFT half: hold the boot combo on the old right half, then a new central pairs with it.
test_boot_hold_then_new_central() {
    start_test boot_hold_then_new_central
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    expect "P1 pairs with C1" 1 1 "Security changed: .* level 2"

    phase 2 central_idle:$SEED_C2:c2 peripheral_boot_hold:$SEED_P1:p1
    expect "P1 sees boot combo held" 2 1 "Boot reset keys held"
    expect "P1 forgets C1" 2 1 "Forgetting split central"

    phase 3 central_idle:$SEED_C2:c2 peripheral_idle:$SEED_P1:p1
    local p1; p1=$(identity 3 1)
    expect "new central C2 pairs with P1" 3 0 "Storing peripheral $p1"
    expect "P1 is secured" 3 1 "Security changed: .* level 2"
}

# Holding the combo too briefly must not forget anything.
test_boot_hold_too_short() {
    start_test boot_hold_too_short
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    phase 2 central_idle:$SEED_C1:c1 peripheral_boot_hold_short:$SEED_P1:p1
    expect_not "P1 does not forget" 2 1 "Forgetting split central"
    expect "P1 reconnects to C1 as usual" 2 1 "Security changed: .* level 2"
}

# Known limit (documents behavior, never fails): only the central forgets (its boot
# combo) while the OLD peripheral, which still has its bond, is on next to a new one.
# The old half wins, and pairing then fails because it still holds the old keys.
# Hence: switch the old half off before using the central's boot combo.
test_central_only_forget_race() {
    start_test central_only_forget_race
    phase 1 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1
    local p1; p1=$(identity 1 1)
    phase 2 central_boot_hold:$SEED_C1:c1
    expect "C1 forgets P1 (boot combo, P1 off)" 2 0 "Forgetting split peripheral $p1"

    phase 3 central_idle:$SEED_C1:c1 peripheral_idle:$SEED_P1:p1 peripheral_idle:$SEED_P2:p2
    local p2; p2=$(identity 3 2)
    if devlog 3 0 | grep -q "Storing peripheral $p1"; then
        log "    note: C1 re-paired with the OLD half P1 ($p1)"
    elif devlog 3 0 | grep -q "Storing peripheral $p2"; then
        log "    note: C1 paired with the NEW half P2 ($p2)"
    else
        log "    note: C1 paired with neither"
    fi
    devlog 3 1 | grep -q "Security changed: .* level 2" && log "    note: old half P1 is secured with C1"
    devlog 3 2 | grep -q "Security changed: .* level 2" && log "    note: new half P2 is secured with C1"
}

# ---------------------------------------------------------------- main

mkdir -p "$BUILD" "$BIN"
build_fw central_idle central idle
build_fw central_press_forget central press_forget
build_fw central_boot_hold central central_boot_hold
build_fw peripheral_idle peripheral idle
build_fw peripheral_boot_hold peripheral boot_hold
build_fw peripheral_boot_hold_short peripheral boot_hold_short
build_host

tests=("$@")
[ ${#tests[@]} -eq 0 ] && tests=($(declare -F | awk '{print $3}' | grep '^test_' | sed 's/^test_//'))
for t in "${tests[@]}"; do "test_$t"; done

log ""
if [ $fails -eq 0 ]; then log "ALL PASSED (${#tests[@]} tests)"; else log "$fails CHECK(S) FAILED — logs in $WORK_ROOT"; fi
exit $((fails > 0))
