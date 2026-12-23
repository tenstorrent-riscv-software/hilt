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
| `frequency`   | integer | `0`       | External ref clock frequency in Hz. `0`: the default of `platform` |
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
- `nor-16m.img` - the same image for a 16 MiB flash part
- `sd.img` - 32 MiB SD card image: a GPT disk with a partition each for
   hilt.simg, the U-Boot environment, the platform-fw FIT and the ascalon-fw
   FIT
- `hilt-rom.bin` / `hilt-rom.elf` - bootrom image
- `hilt-rom_h.hex` / `hilt-rom_l.hex` - bootrom memory files for HAPS

### Boot media layout

In NOR flash the images are at fixed offsets. An SD card has a GPT, with these
partitions:

| Partition | Name          | Contents               |
|-----------|---------------|------------------------|
| 1         | `hilt`        | HILT boot stage SIMG   |
| 2         | `u-boot-env`  | U-Boot environment     |
| 3         | `platform-fw` | platform-fw FIT        |
| 4         | `ascalon-fw`  | ascalon-fw FIT         |

The mask ROM loads the HILT boot stage from the first partition in use,
whatever its name. HILT finds the partitions of the images it loads by name,
so their position does not matter to it. The NOR offsets, the partition names
and the image size limits are defined in `src/include/platform/layout.h`,
which `tools/mknor.py` and `tools/mksd.py` read to build `nor.img` and
`sd.img`.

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
is sent the same way, from `platform-fw.fit` unless `PLATFORM_FW_FIT` names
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
   image is written to its load address as its data arrives. Two kinds of
   check follow from that:

   - Before an image is written, its load range is checked, and so is the FIT
     structure that describes it. Images may only load to SRAM that HILT does
     not use, or to the CPL SRAM. DDR is not a destination: a platform
     firmware FIT that loads to DDR is refused, from the UART and from NOR or
     SD alike, which no longer take any address. A window for DDR belongs here
     once the platform says where DDR may be written and when it is ready.
   - The images are checked against their crc32 once the whole FIT is in, so
     that no ACK waits for a hash. By then the data is already in memory: a
     FIT that fails its hashes, or that stops half way, can have overwritten
     the free SRAM or the CPL SRAM it was loading to. What a failure prevents
     is the run: nothing is executed, and HILT asks for the FIT again.

   Once it is complete and checked, HILT hands off to its firmware image.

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

   The console baud rate is a boot setting, set when the image is built with
   `-Dbaud=`, and is 9600 by default. A sender that sends 128 byte packets takes longer.

## Boot settings

The boot settings are a small struct in the HILT image that holds the settings
HILT starts with. HILT reads these from the struct at runtime and does not
depend on compile time options, so they can be read and changed in a built
image without rebuilding HILT. See [bset](#bset) for more details.

The struct sits at a fixed offset, `0x400` from the start of the image, and
`0x100` bytes are reserved for it. The `platform`, `baud` and `frequency`
meson options set the values a freshly built image holds.

The layout is `struct boot_settings` in
[src/include/platform/boot_settings.h](src/include/platform/boot_settings.h).

| Offset | Size | Member             | Description                                   |
|--------|------|--------------------|-----------------------------------------------|
| `0x00` | 4    | `magic`            | `0x54455342`, the ASCII string `BSET`         |
| `0x04` | 2    | `size`             | Size of the boot settings in bytes            |
| `0x06` | 2    | `version`          | Minor version of the layout                   |
| `0x08` | 4    | `flags`            | Which members the user has set                |
| `0x0C` | 1    | `platform`         | `1` EVB (and QEMU), `2` SLT, `3` HAPS boot model, `4` HAPS PCIe model |
| `0x0D` | 1    | reserved           | Zero                                          |
| `0x0E` | 2    | `options`          | Bitmask of boot options, `BOOT_OPTIONS_*`     |
| `0x10` | 4    | `baud`             | Console baud rate                             |
| `0x14` | 4    | `frequency`        | External ref clock frequency in Hz. `0`: the default of `platform` |
| `0x18` | 8    | `cpl_cluster_fuse` | The CPL's cluster fuse word                   |
| `0x20` | 8    | `cpl_reset_vector` | Where the Ascalon cores start                 |

The `version` field contains the minor version of the layout. Software
is able to understand a table with a greater version. Incompatible
changes require a new magic number.

A set bit in `flags` means the user set that member. A clear bit means the
member holds the default the image was built with. `flags` is zero in a
freshly built image. `options` has no bit in `flags`.

The bits of `options` are the `BOOT_OPTIONS_*` in
[src/include/boot_options.h](src/include/boot_options.h).

| Bit | Option                         | When set                               |
|-----|--------------------------------|----------------------------------------|
| 0   | `BOOT_OPTIONS_SRAM_BOOT`       | Ascalon boots from SRAM instead of DDR |
| 1   | `BOOT_OPTIONS_NO_DDR_TRAINING` | DDR training is not run                |
| 2   | `BOOT_OPTIONS_NO_WATCHDOG`     | The watchdogs are not started          |
| 3   | `BOOT_OPTIONS_RCPU_BYPASS`     | Leave the RCPU and NOCC PLLs in bypass running at 24MHz |
| 4   | `BOOT_OPTIONS_HSIO_BYPASS`     | Leave the HSIO PLL in bypass running at 24MHz |
| 5   | `BOOT_OPTIONS_SD_HIGH_SPEED`   | With the HSIO in bypass, run the SD card clock at 24MHz instead of 400KHz |
| 6   | `BOOT_OPTIONS_SD_MULTIBLOCK`   | Read the SD card with multiple block reads (CMD18) instead of one block per command (CMD17) |
| 7   | `BOOT_OPTIONS_ASC_BOOT_PSTATE` | Leave the Ascalon cores at the boot pstate, 800MHz, instead of raising them to 1380MHz |
| 8   | `BOOT_OPTIONS_BYPASS_LOAD_IMAGES` | Don't load the images from the boot medium; they are already in memory (e.g. loaded over JTAG), so jump to them there |

To achieve the SD boot behavior of the Atlantis bootrom (ZSBL) run with
BOOT_OPTIONS_HSIO_BYPASS set.

A member never moves or changes meaning. A new member is added at the end with
the next free flag. The `version` should be incremented when new members are added.

### Bset

The script [tools/bset.py](tools/bset.py) can be used to read and modify
the boot settings after compiling HILT. It can be useful for debugging
to turn on and off different settings quickly without rebuilding.

bset.py works on a simg or a bin. `show` prints each member.

```sh
$ tools/bset.py show build/hilt.simg
build/hilt.simg: SIMG, boot settings at offset 0x400, version 1, 40 bytes
  platform          1 (evb)  [default]
  options           0x0 (none)
  baud              9600  [default]
  frequency         0 (0 MHz)  [default]
  cpl_cluster_fuse  0x0 (harvest strap 0x00, cores enabled: none)  [default]
  cpl_reset_vector  0x0  [default]
```

`set` takes one or more `NAME=VALUE` pairs. It writes each member and sets its
bit in `flags`.

```sh
tools/bset.py set build/hilt.simg baud=115200 platform=slt
```

`options` takes a comma separated list of the option names or the raw
value. It replaces the whole of `options`, so an option that
is left out of the list is cleared.

```sh
$ tools/bset.py set build/hilt.simg options=no-watchdog,sram-boot
  options = 0x5 (sram-boot, no-watchdog)
build/hilt.simg: 1 member(s) changed
```

For a SIMG, `set` also updates the payload CRC, the payload hash and the header
CRC.

`nor.img` and `sd.img` hold a copy of `hilt.simg` and `bset.py` does not read
them, so build them again from the changed SIMG with `tools/mknor.py` or
`tools/mksd.py`:

```sh
tools/mksd.py -o build/sd.img build/hilt.simg build/platform-fw.fit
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
| `0x06` | 2    | `version`          | Minor version of the layout                   |
| `0x08` | 2    | `options`          | Bitmask of boot options, `BOOT_OPTIONS_*`     |
| `0x0A` | 1    | reserved           | Zero                                          |
| `0x0B` | 1    | `platform`         | Platform type, as in the boot settings        |
| `0x0C` | 4    | `flags`            | Which optional members hold a value           |
| `0x10` | 4    | `mtimer_frequency` | Rate of the RCPU machine timer in Hz          |
| `0x14` | 4    | `uart_frequency`   | Rate of the UART peripheral clock in Hz       |
| `0x18` | 8    | `cpl_cluster_fuse` | Optional: the CPL's cluster fuse word         |
| `0x20` | 8    | `cpl_reset_vector` | Optional: where the Ascalon cores start       |

The `version` field contains the minor version of the layout. Software
is able to understand a table with a greater version. Incompatible
changes require a new magic number.

An optional member holds a value only when its bit in `flags` is set
(`BOOT_INFO_FLAGS_CPL_CLUSTER_FUSE` is bit 0, `BOOT_INFO_FLAGS_CPL_RESET_VECTOR`
is bit 1). Otherwise it is zero and the next stage uses its own default.

The bits of `options` are the same `BOOT_OPTIONS_*` as in the
[boot settings](#boot-settings), which is where HILT copies them from.

A member never moves or changes meaning. A new member is added at the end, and
`size` tells the reader whether it is there. The `version` should be
incremented when new members are added. The RCPU runtime firmware
keeps its own copy of this struct, which has to stay in step with this one.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for information on how to contribute to this project.

Commits must be signed off by their author, C code must be formatted with
clang-format and the python tools must pass ruff, all of which CI checks. To
check changes as they're committed, install [prek](https://prek.j178.dev/)
and enable the hooks:

```sh
prek install
```

Or run clang-format by hand, using the version given in
`.pre-commit-config.yaml`:

```sh
git ls-files -z -- '*.c' '*.h' ':!lib/libfdt' ':!lib/compiler-rt' ':!lib/ymodem' | xargs -0 clang-format -i
```

and ruff, which reads its rules from `ruff.toml`:

```sh
ruff check tools/
```

## License

This project is licensed under the terms described in:

* [LICENSE](LICENSE) – code license
* [LICENSE_understanding.txt](LICENSE_understanding.txt) – license summary and clarification
* [LICENSE-DOCS](LICENSE-DOCS) – Creative Commons license for all documentation and logos
