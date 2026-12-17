#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
#
# Boot the HILT bootrom image on the RCPU of the tt-atlantis QEMU machine, with
# the built NOR flash image attached, then with the built SD card image, and
# then over the UART, and check on the RCPU console each time that the HILT boot
# stage runs. For NOR and SD it has to get as far as handing off to the platform
# firmware.
#
# The bootrom image is loaded into the RCPU boot ROM with QEMU's generic loader
# device. It loads the HILT boot stage from the boot medium, which in turn
# loads the platform firmware from it.
#
# For a UART boot the bootrom waits on the RCPU console UART, which QEMU
# attaches to a pty, for hilt.simg to be sent with YMODEM. The boot stage then
# waits there for the platform firmware FIT, which is sent the same way, and
# hands off to it. The uart-retry boot sends the boot stage something that is
# not a FIT first, which it has to refuse and ask for again, before the FIT.
# See uart_fit_faults.py for sending the FIT through a line with faults.
#
# Environment:
#   BOOT_MODES  boot media to test, in order, of nor, sd, uart and uart-retry
#               (default: "nor sd uart uart-retry")
#   BUILD       meson build dir with nor-qemu.img, sd-qemu.img, hilt.simg and hilt-rom.bin
#               (default: build)
#   YMODEM_SEND ymodem_send style tool, run as "$YMODEM_SEND <tty> <file>", that
#               sends hilt.simg and the FIT for the uart boots
#               (default: sb from lrzsz)
#   PLATFORM_FW_FIT  the platform firmware FIT to send for the uart boots
#               (default: $BUILD/platform-fw-qemu.fit)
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

BOOT_MODES=${BOOT_MODES:-nor sd uart uart-retry}
YMODEM_SEND=${YMODEM_SEND:-}
PLATFORM_FW_FIT=${PLATFORM_FW_FIT:-$BUILD/platform-fw-qemu.fit}
BOOTROM=${BOOTROM:-$BUILD/hilt-rom.bin}
RCPU_CPU=${RCPU_CPU:-7}

for f in "$BOOTROM" "$QEMU_BUILD/qemu-system-riscv64"; do
    [ -e "$f" ] || { echo "missing: $f" >&2; exit 1; }
done

# HILT sets the timer to 600 MHz once the PLL has locked, but QEMU's cycle
# counter stays at 24 MHz, so the delays and timeouts of the boot take about 25
# times as long as on the hardware. A QEMU that has the pll-no-lock property of
# the PRCM can be told that the PLL never locks, which keeps HILT at 24 MHz. A
# QEMU without it does not take the option, so it is only used if it is there.
pll_args=()
if grep -aq "pll-no-lock" "$QEMU_BUILD/qemu-system-riscv64"; then
    pll_args=(-global "driver=tt.atlantis.prcm.rcpu,property=pll-no-lock,value=true")
fi

# RCPU boot ROM base address, where the RCPU starts executing.
RCPU_ROM_ADDR=0x40000

QEMU_PID=
SEND_PID=
stop_qemu() {
    if [ -n "$SEND_PID" ]; then
        # The sender runs in its own process group: kill sb with it, which
        # holds the pty, and not only the shell that started it.
        kill -- "-$SEND_PID" 2>/dev/null || kill "$SEND_PID" 2>/dev/null || true
        wait "$SEND_PID" 2>/dev/null || true
        SEND_PID=
    fi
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

# Send a file to the RCPU console pty with YMODEM, and wait for the sender.
send_file() {
    local pty=$1 file=$2

    if [ -n "$YMODEM_SEND" ]; then
        "$YMODEM_SEND" "$pty" "$file"
    else
        # sb talks YMODEM on stdin and stdout, which need to be a raw tty.
        stty -F "$pty" raw -echo
        sb -q "$file" <"$pty" >"$pty"
    fi
}

# The sender has to finish, and with success, as well: HILT handing off is not
# enough when the sender never got its last ACK. Given a while to do so.
sender_done() {
    local rc=0

    for _ in $(seq 30); do
        if ! kill -0 "$SEND_PID" 2>/dev/null; then
            wait "$SEND_PID" || rc=$?
            SEND_PID=
            return "$rc"
        fi
        sleep 1
    done
    return 1
}

# Wait for the console to have said text n times, for up to TIMEOUT seconds.
wait_console() {
    for _ in $(seq "$TIMEOUT"); do
        [ "$(grep -ac "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0
        sleep 1
    done
    return 1
}

# Send the boot stage, then the FIT it waits for. The bootrom polls for the
# sender, so it does not matter that it may not be waiting yet. An optional
# third file is sent before the FIT, and has to be refused.
uart_send() {
    local pty=$1 console=$2 first=${3:-}

    local prompts=1

    send_file "$pty" "$BUILD/hilt.simg" || return 1
    if [ -n "$first" ]; then
        wait_console "$console" "waiting for the FIT" 1 || return 1
        send_file "$pty" "$first" || true
        wait_console "$console" "send it again" 1 || return 1
        prompts=2
    fi
    wait_console "$console" "waiting for the FIT" "$prompts" || return 1
    send_file "$pty" "$PLATFORM_FW_FIT"
}

# Boot from one medium, nor or sd. Returns non-zero if the boot stage does not
# get to the handoff.
boot_test() {
    local mode=$1
    local console=$BUILD/rcpu-console-$mode.log
    local asc_log=$BUILD/asc-console-$mode.log
    local medium mode_name
    local -a drive=() console_args

    # The image to boot from, how it is attached and the name HILT prints for
    # the boot mode.
    case "$mode" in
    nor)
        medium=$BUILD/nor-qemu.img
        drive=(-drive "if=mtd,format=raw,file=$medium")
        mode_name=NOR
        ;;
    sd)
        medium=$BUILD/sd-qemu.img
        # SDIO0, the controller the RCPU boots from, takes the third SD drive.
        drive=(-drive "if=sd,index=2,format=raw,file=$medium")
        mode_name=SD
        ;;
    uart | uart-retry)
        # The images are sent over the RCPU console UART instead.
        medium=$BUILD/hilt.simg
        mode_name=UART
        [ -e "$PLATFORM_FW_FIT" ] || { echo "missing: $PLATFORM_FW_FIT" >&2; return 1; }
        command -v "${YMODEM_SEND:-sb}" >/dev/null ||
            { echo "missing: ${YMODEM_SEND:-sb}, install lrzsz or set YMODEM_SEND" >&2; return 1; }
        ;;
    *)
        echo "BOOT_MODES can hold nor, sd, uart and uart-retry, not '$mode'" >&2
        return 1
        ;;
    esac

    [ -e "$medium" ] || { echo "missing: $medium" >&2; return 1; }

    rm -f "$console"
    local qemu_out=$BUILD/qemu-stdout-$mode.log
    if [ "${mode#uart}" != "$mode" ]; then
        # QEMU prints the pty it opened on stdout. The console is logged by
        # the chardev, as the pty is used to send the image.
        console_args=(-chardev "pty,id=rcpu,logfile=$console" -serial chardev:rcpu)
    else
        console_args=(-serial "file:$console")
    fi
    "$QEMU_BUILD/qemu-system-riscv64" \
        -M tt-atlantis,rcpu=on \
        ${pll_args[@]+"${pll_args[@]}"} \
        -device "loader,file=$BOOTROM,addr=$RCPU_ROM_ADDR,cpu-num=$RCPU_CPU,force-raw=on" \
        -global "driver=tt.atlantis.prcm.rcpu,property=boot-mode,value=${mode%%-*}" \
        -display none \
        -serial "file:$asc_log" \
        "${console_args[@]}" \
        -L "$QEMU_BUILD" -L "$QEMU_BUILD/share/qemu" \
        "${drive[@]}" \
        -monitor none >"$qemu_out" 2>&1 &
    QEMU_PID=$!

    if [ "${mode#uart}" != "$mode" ]; then
        local pty=
        for _ in $(seq "$TIMEOUT"); do
            pty=$(sed -n 's|.*redirected to \(/dev/pts/[0-9]*\) .*|\1|p' "$qemu_out")
            [ -n "$pty" ] && break
            sleep 1
        done
        [ -n "$pty" ] || { stop_qemu; echo "FAIL: QEMU did not open a pty" >&2; return 1; }
        # Send in the background, the console is checked below. For the retry
        # the first thing sent in place of the FIT is hilt.simg, which is not
        # one.
        set -m
        uart_send "$pty" "$console" "$([ "$mode" = uart-retry ] && echo "$medium")" \
            >"$BUILD/ymodem-send.log" 2>&1 &
        SEND_PID=$!
        set +m
    fi

    for _ in $(seq "$TIMEOUT"); do
        if boot_stage_complete "$mode_name" "$console" &&
            { [ "$mode" != uart-retry ] || grep -aq "send it again" "$console"; }; then
            if [ -n "$SEND_PID" ] && ! sender_done; then
                stop_qemu
                echo "--- RCPU console, $mode_name boot ---" >&2
                cat "$console" >&2 || true
                echo "FAIL: HILT booted from $mode_name, but the YMODEM sender did not finish with success" >&2
                return 1
            fi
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
