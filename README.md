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

### Version

Every image carries a build banner that says which source it was built from:

```
TT-FW: hilt 89c317a (built Dec 11 2026 09:56:43, gcc 13.2.0)
TT-FW: hilt 89c317a-dirty by Jane Doe (built Dec 11 2026 09:56:43, gcc 13.2.0)
```

- `TT-FW: ` is the prefix that the banner of firmware components start
  with, so one search finds them all in an image or a console log. The
  component name, `hilt`, follows it.
- The version is the output of `git describe --always --dirty`: the nearest
  annotated tag, the number of commits since it and the commit hash, or just
  the abbreviated commit hash when no annotated tag is reachable.
- When the tree has uncommitted changes, `-dirty` is added, followed by who
  built it: the `git config user.name` of the checkout, or the login name
  when that is not set.
- The date and time are when `build_info.c` was compiled. meson takes the
  version again on every build, but only recompiles the banner when the
  version changed.
- The compiler version is that of the cross compiler.

HILT prints the banner as the first line on the console, in both the SRAM and
the bootrom image. It is also kept in its own `.build_info` section, so the
version of an image can be read without running it:

```sh
strings build/hilt.bin | grep '^TT-FW: '
```

The same search on `nor.img` or `sd.img` lists every component in it that
carries a banner.

The banner comes from `src/build_info.c.in`, which meson's `vcs_tag()` fills
in with the output of `tools/vcs_tag.py`. The project version in
`meson.build` is not part of it.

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
