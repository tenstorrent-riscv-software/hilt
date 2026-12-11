#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
#
# Boot the HILT bootrom image on the RCPU of the tt-atlantis QEMU machine, with
# the built NOR flash image attached and then with the built SD card image, and
# check on the RCPU console each time that the HILT boot stage gets as far as
# handing off to the platform firmware.
#
# The bootrom image is loaded into the RCPU boot ROM with QEMU's generic loader
# device. It loads the HILT boot stage from the boot medium, which in turn
# loads the platform firmware from it.
#
# Environment:
#   BOOT_MODES  boot media to test, in order, of nor and sd (default: "nor sd")
#   BUILD       meson build dir with nor.img, sd.img and hilt-rom.bin
#               (default: build)
#   QEMU_BUILD  dir with qemu-system-riscv64
#               (default: ../out/qemu relative to the repo, the cihub layout)
#   BOOTROM     raw binary to load as the RCPU boot ROM
#               (default: $BUILD/hilt-rom.bin)
#   RCPU_CPU    QEMU CPU index of the RCPU. It follows the Ascalon cores, so
#               it is 7 with the default of 8 CPUs.       (default: 7)
#   TIMEOUT     seconds to wait for the handoff           (default: 60)

set -euo pipefail

# Resolve a user-supplied BOOTROM path before changing directory.
if [ -n "${BOOTROM:-}" ]; then
    [ -e "$BOOTROM" ] || { echo "missing: $BOOTROM" >&2; exit 1; }
    BOOTROM=$(readlink -f "$BOOTROM")
fi

cd "$(dirname "$0")/../.."

BUILD=${BUILD:-build}
QEMU_BUILD=${QEMU_BUILD:-$PWD/../out/qemu}
TIMEOUT=${TIMEOUT:-60}

BOOT_MODES=${BOOT_MODES:-nor sd}
BOOTROM=${BOOTROM:-$BUILD/hilt-rom.bin}
RCPU_CPU=${RCPU_CPU:-7}

for f in "$BOOTROM" "$QEMU_BUILD/qemu-system-riscv64"; do
    [ -e "$f" ] || { echo "missing: $f" >&2; exit 1; }
done

# RCPU boot ROM base address, where the RCPU starts executing.
RCPU_ROM_ADDR=0x40000

QEMU_PID=
stop_qemu() {
    if [ -n "$QEMU_PID" ]; then
        kill "$QEMU_PID" 2>/dev/null || true
        wait "$QEMU_PID" 2>/dev/null || true
        QEMU_PID=
    fi
}
trap stop_qemu EXIT

# The HILT bootrom prints "HILT: complete" as well, before it hands off to the
# boot stage. Only the one from the boot stage, which runs from SRAM, means
# that the platform firmware was loaded. The boot stage also has to report the
# boot mode under test, so that a boot from another medium does not pass.
boot_stage_complete() {
    awk -v banner="^HILT SRAM: boot mode $1," '
         $0 ~ banner { sram = 1 }
         sram && /^HILT: complete/ { found = 1 }
         END { exit !found }' "$2" 2>/dev/null
}

# Boot from one medium, nor or sd. Returns non-zero if the boot stage does not
# get to the handoff.
boot_test() {
    local mode=$1
    local console=$BUILD/rcpu-console-$mode.log
    local asc_log=$BUILD/asc-console-$mode.log
    local medium drive mode_name

    # The image to boot from, how it is attached and the name HILT prints for
    # the boot mode.
    case "$mode" in
    nor)
        medium=$BUILD/nor-qemu.img
        drive="if=mtd,format=raw,file=$medium"
        mode_name=NOR
        ;;
    sd)
        medium=$BUILD/sd-qemu.img
        # SDIO0, the controller the RCPU boots from, takes the third SD drive.
        drive="if=sd,index=2,format=raw,file=$medium"
        mode_name=SD
        ;;
    *)
        echo "BOOT_MODES can hold nor and sd, not '$mode'" >&2
        return 1
        ;;
    esac

    [ -e "$medium" ] || { echo "missing: $medium" >&2; return 1; }

    rm -f "$console"
    "$QEMU_BUILD/qemu-system-riscv64" \
        -M tt-atlantis,rcpu=on \
        -device "loader,file=$BOOTROM,addr=$RCPU_ROM_ADDR,cpu-num=$RCPU_CPU,force-raw=on" \
        -global "driver=tt.atlantis.prcm.rcpu,property=boot-mode,value=$mode" \
        -display none \
        -serial "file:$asc_log" \
        -serial "file:$console" \
        -L "$QEMU_BUILD" -L "$QEMU_BUILD/share/qemu" \
        -drive "$drive" \
        -monitor none &
    QEMU_PID=$!

    for _ in $(seq "$TIMEOUT"); do
        if boot_stage_complete "$mode_name" "$console"; then
            stop_qemu
            echo "--- RCPU console, $mode_name boot ---"
            cat "$console"
            echo "PASS: HILT booted from $mode_name via $BOOTROM"
            return 0
        fi
        if ! kill -0 "$QEMU_PID" 2>/dev/null; then
            echo "FAIL: QEMU exited early" >&2
            break
        fi
        sleep 1
    done
    stop_qemu

    echo "--- RCPU console, $mode_name boot ---" >&2
    cat "$console" >&2 || true
    echo "FAIL: the HILT boot stage did not boot from $mode_name and print \"HILT: complete\" within ${TIMEOUT}s" >&2
    return 1
}

# Every medium is tested, even after one has failed.
failed=
for mode in $BOOT_MODES; do
    boot_test "$mode" || failed="$failed $mode"
done

if [ -n "$failed" ]; then
    echo "FAIL: boot from:$failed" >&2
    exit 1
fi
