![HILT logo](img/logo.png)

# HILT

## Overview
HILT is the bootloader for the Tenstorrent Atlantis SoC System Management
Controller (SMC). Runs on the Rondel based RCPU, the Atlantis SMC.

HILT can be compiled to run in maskrom, as hilt-bootrom, or in SRAM, as
the first stage bootloader (FSBL), hilt. hilt-bootrom is not the actual
Atlantis bootrom but the intention is that it is functionally equivalent
and can be used as a reference project.

### Hardware Support

HILT currently only supports running on the Atlantis platform, qemu or
emulation.

## Using

### Prerequisites

Required tools:

* riscv64-unknown-elf-gcc
* meson
* ninja
* Python 3

If not providing the platform-fw.fit via the `platform-fw` option, HILT
will generate a placeholder image. The following tools are required:
* binman
* u-boot-tools
* device-tree-compiler
* python3-libfdt

The placeholder platform-fw FIT has the CPL firmware, `cpl-fw`, from
`src/arch/riscv/cplfw_data.bin`. That is the last good, valid image used in the
corelabs repo, and a static binary is checked in for the time being.

### Building

To build the application, run the following command:

```sh
meson setup build --cross-file cross/riscv32-rondel.ini
ninja -C build
```

The following meson options can be set at build time:

| Option        | Type    | Default   | Description                                       |
|---------------|---------|-----------|---------------------------------------------------|
| `platform-fw` | string  | `''`      | Platform firmware FIT to add to the NOR           |
| `ascalon-fw`  | string  | `''`      | Ascalon firmware FIT to add to the NOR            |
| `frequency`   | integer | `0`       | System clock in Hz. `0` selects 24 MHz.           |
| `baud`        | integer | `9600`    | Console baud rate.                                |
| `platform`    | combo   | `silicon` | `silicon` (also QEMU), `haps-boot` or `haps-pcie` |

Options are set with `-D<option>=<value>`. For example, to provide a platform-fw binary:

```sh
meson setup build --cross-file cross/riscv32-rondel.ini \
    -Dplatform-fw=/path/to/platform-fw.fit
```

Build outputs are produced in the build/ directory:

- `hilt.bin` / `hilt.elf` - the firmware targeting RCPU SRAM.
- `hilt.simg` - a simg of hilt.bin
- `platform-fw.fit` - a placeholder platform-fw FIT, built when no
  `platform-fw` is given. Needs U-Boot's `binman` on `PATH`.
- `nor.img` - 32 MiB NOR flash image holding hilt.simg and the platform-fw FIT
   and, when `ascalon-fw` is given, the ascalon-fw FIT
- `sd.img` - 32 MiB SD card image holding the FITs and simgs, at the same
   offsets as in the NOR image
- `platform-fw-qemu.fit`, `nor-qemu.img`, `sd-qemu.img` - the same for the
  tt-atlantis QEMU, which does not model the CPL SRAM: the placeholder FIT loads
  cpl-fw to unused SRAM instead of `0xa2140000`. `tests/target` boots these.
- `hilt-rom.bin` / `hilt-rom.elf` - bootrom image
- `hilt-rom_h.hex` / `hilt-rom_l.hex` - bootrom memory files for HAPS

### Host unit tests

Unit tests can be run natively on the host running:

```sh
meson setup build-host
meson test -C build-host
```

### Boot test on QEMU

The generated NOR and SD card images can be tested on the `tt-atlantis`
machine of the Tenstorrent QEMU fork. It requires a QEMU build at ../out/qemu;
set `QEMU_BUILD` to use a build somewhere else. The HILT bootrom image,
`build/hilt-rom.bin`, is loaded into the RCPU boot ROM. It loads HILT from the
boot medium and hands off execution to it. The test boots from the NOR image,
then from the SD card image and then over the UART.

```sh
./tests/target/run-qemu-boot.sh
```

Set `BOOT_MODES` to test only one of them:

```sh
BOOT_MODES=sd ./tests/target/run-qemu-boot.sh
```

The UART boot makes the bootrom wait on the RCPU console for `hilt.simg` to be
sent with YMODEM. The boot stage then waits for the platform firmware FIT, which
is sent the same way, from `platform-fw-qemu.fit` unless `PLATFORM_FW_FIT` names
another, and has to hand off to it. The test sends them with `sb` from lrzsz.
Set `YMODEM_SEND` to use another sender, which is run as `$YMODEM_SEND <tty>
<file>`, such as `ymodem_send`. A second UART boot, `uart-retry`, first sends
the boot stage a file that is not a FIT, which it has to refuse and ask for again.

CI runs this test on every change, against a prebuilt QEMU that is published
as a release by the CI of the QEMU branch. The same build can be used locally:

```sh
curl -sSfL https://github.com/tenstorrent-riscv-software/qemu/releases/download/tt-atlantis-latest/qemu-tt-atlantis-x86_64.tar.xz | tar -xJ
QEMU_BUILD=$PWD/qemu-tt-atlantis ./tests/target/run-qemu-boot.sh
```

A boot passes once the HILT boot stage prints `HILT: complete` on the RCPU
console, which it does just before it hands off to the platform firmware. The
placeholder platform firmware, built when the `platform-fw` option is not set,
is enough.

To boot a different RCPU boot ROM image, set `BOOTROM` to a raw binary:

```sh
BOOTROM=/path/to/bootrom.bin tests/target/run-qemu-boot.sh
```

### UART boot

When the RCPU boot mode straps select UART, HILT takes its images over the
console UART, UART0, with YMODEM, in two steps. Use any YMODEM sender on a
terminal that is raw, at the console baud rate. Nothing else is printed on
the UART while a transfer runs. When what arrives is no good, HILT says so and
waits for it to be sent again, for as long as it takes to get a good one.

1. The bootrom prints `waiting for the SIMG via Ymodem` and polls with `C`,
   for as long as it takes for a sender to start. The SIMG is written straight
   to its load address in the SRAM that is free, checked like one read from NOR
   or SD, and executed:

   ```sh
   sb build/hilt.simg < /dev/ttyUSB0 > /dev/ttyUSB0
   ```

2. The HILT boot stage prints `waiting for the FIT via Ymodem` and takes the
   platform firmware FIT the same way. The FIT is not held in memory: each
   image is written to its load address as its data arrives. The images are
   checked against their crc32 once the whole FIT is in, so that no ACK waits for
   a hash, and nothing is run if one fails. Images may only load to SRAM that
   HILT does not use, or to the CPL SRAM. The FIT is validated before anything
   is written, so a bad FIT leaves memory alone. Once it is complete, HILT hands
   off to its firmware image.

   ```sh
   sb build/platform-fw.fit < /dev/ttyUSB0 > /dev/ttyUSB0
   ```

   The transfer takes as long as the wire does. YMODEM sends the file in
   1024 byte packets of 1029 bytes, at 10 bits a byte on the line, and waits
   for each to be ACKed. With the receiver's work on each packet that comes to
   about 1.07 s a packet at 9600 baud and 0.1 s at 115200 baud. The images are
   then checked, which takes a fraction of a second at 5 MHz. As an estimate:

   | FIT size            | 9600 baud | 115200 baud |
   |---------------------|-----------|-------------|
   | 66 KB (placeholder) | 70 s      | 7 s         |
   | 256 KB              | 4.5 min   | 27 s        |
   | 768 KB (the slot)   | 14 min    | 80 s        |

   The console baud rate is set at build time, with `-Dbaud=`, and is 9600 by
   default. A sender that sends 128 byte packets takes longer.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for information on how to contribute to this project.

Commits must be signed off by their author, and C code must be formatted
with clang-format, both of which CI checks. To check changes as they're
committed, install [prek](https://prek.j178.dev/) and enable the hooks:

```sh
prek install
```

Or run clang-format by hand, using the version given in
`.pre-commit-config.yaml`:

```sh
git ls-files -z -- '*.c' '*.h' ':!lib/libfdt' ':!lib/ymodem' | xargs -0 clang-format -i
```

## License

This project is licensed under the terms described in:

* [LICENSE](LICENSE) – code license
* [LICENSE_understanding.txt](LICENSE_understanding.txt) – license summary and clarification
* [LICENSE-DOCS](LICENSE-DOCS) – Creative Commons license for all documentation and logos
