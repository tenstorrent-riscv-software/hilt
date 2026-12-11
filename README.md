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
boot medium and hands off execution to it. The test boots from the NOR image
and then from the SD card image.

```sh
./tests/target/run-qemu-boot.sh
```

Set `BOOT_MODES` to test only one of them:

```sh
BOOT_MODES=sd ./tests/target/run-qemu-boot.sh
```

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

## Boot info

When HILT hands off to the next stage firmware it passes the hart ID in `a0` and
the address of a boot info struct in `a1`. The boot info tells the next stage
how the system was booted: the values it cannot find out for itself, such as
the clock rates HILT left running. The struct lives in HILT's RAM, so the next
stage has to copy what it needs before it reuses that memory. The bootrom image
does not pass a boot info, and `a1` is 0.

The layout is `struct boot_info` in
[src/include/boot_info.h](src/include/boot_info.h).

| Offset | Size | Member             | Description                                   |
|--------|------|--------------------|-----------------------------------------------|
| `0x00` | 4    | `magic`            | `0x464E4942`, the ASCII string `BINF`         |
| `0x04` | 2    | `size`             | Size of the boot info in bytes                |
| `0x06` | 2    | `version`          | Version of the layout, currently `1`          |
| `0x08` | 2    | `options`          | Bitmask of boot options, `BOOT_OPTIONS_*`     |
| `0x0A` | 2    | reserved           | Zero                                          |
| `0x0C` | 4    | `flags`            | Which optional members hold a value           |
| `0x10` | 4    | `mtimer_frequency` | Rate of the RCPU machine timer in Hz          |
| `0x14` | 4    | `lsio_frequency`   | Rate of the LSIO peripheral clock in Hz       |
| `0x18` | 8    | `cpl_cluster_fuse` | Optional: the CPL's cluster fuse word         |
| `0x20` | 8    | `cpl_reset_vector` | Optional: where the Ascalon cores start       |

An optional member holds a value only when its bit in `flags` is set
(`BOOT_INFO_FLAGS_CPL_CLUSTER_FUSE` is bit 0, `BOOT_INFO_FLAGS_CPL_RESET_VECTOR`
is bit 1). Otherwise it is zero and the next stage uses its own default.

| Bit | Option                         | When set                               |
|-----|--------------------------------|----------------------------------------|
| 0   | `BOOT_OPTIONS_SRAM_BOOT`       | Ascalon boots from SRAM instead of DDR |
| 1   | `BOOT_OPTIONS_NO_DDR_TRAINING` | DDR training is not run                |
| 2   | `BOOT_OPTIONS_NO_WATCHDOG`     | The watchdogs are not started          |

The boot options above are not implemented in HILT yet.

A member never moves or changes meaning. A new member is added at the end, and
`size` tells the reader whether it is there. The RCPU runtime firmware,
keeps its own copy of this struct, which has to stay in step with this one.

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
git ls-files -z -- '*.c' '*.h' ':!lib/libfdt' ':!lib/compiler-rt' | xargs -0 clang-format -i
```

## License

This project is licensed under the terms described in:

* [LICENSE](LICENSE) – code license
* [LICENSE_understanding.txt](LICENSE_understanding.txt) – license summary and clarification
* [LICENSE-DOCS](LICENSE-DOCS) – Creative Commons license for all documentation and logos
