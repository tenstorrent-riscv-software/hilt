# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.

project(
  'hilt',
  'c',
  version: '0.1',
  license: 'Apache-2.0',
  meson_version: '>=1.4.0',
  default_options: [
    'c_std=gnu23,gnu2x',
    'warning_level=2',
    'werror=true',
    'buildtype=minsize',
    'b_staticpic=false',
  ],
)

# src/arch/riscv/include/csr.h does not support -O0, plain is -O0.
if get_option('optimization') in ['0', 'plain']
  error('-O0 is not supported, minimum of -O1 is required.')
endif

hilt_inc = include_directories(
    'src',
    'src/include',
    'src/arch/riscv/include',
)

# simg parsing source code. Must be able to be compiled on the host for testing
image_sources = files(
  'src/crc32.c',
  'src/memcopy32.c',
  'src/image/simg.c',
  'src/image/boot_image.c',
  'src/image/load_window.c',
)
fit_sources = files('src/image/fit.c', 'src/image/fit_stream.c')
# Block device and partition table code, also compiled on the host for testing
block_sources = files('src/block/block.c', 'src/block/gpt.c')

python = find_program('python3')
bin2hex = files('tools/bin2hex.py')
mksimg= files('tools/mksimg.py')
mknor = files('tools/mknor.py')
mksd = files('tools/mksd.py')

# Vendored libfdt is not built from lib/libfdt/meson.build. The headers are
# system includes so that warnings in them do not fail hilt's werror build.
libfdt_inc = include_directories('lib/libfdt', is_system: true)
libfdt_sources = files(
  'lib/libfdt/fdt.c',
  'lib/libfdt/fdt_addresses.c',
  'lib/libfdt/fdt_check.c',
  'lib/libfdt/fdt_empty_tree.c',
  'lib/libfdt/fdt_overlay.c',
  'lib/libfdt/fdt_ro.c',
  'lib/libfdt/fdt_rw.c',
  'lib/libfdt/fdt_strerror.c',
  'lib/libfdt/fdt_sw.c',
  'lib/libfdt/fdt_wip.c',
)

if meson.is_cross_build()
  # ---- Firmware ----
  cc = meson.get_compiler('c')

  # Header hygiene: the distro toolchain puts newlib headers on the default
  # include path; use -nostdinc and re-add only GCC's internal headers.
  # Everything else comes from the picolibc subproject.
  gcc_include_dir = run_command(
    cc.cmd_array() + ['-print-file-name=include'],
    check: true,
  ).stdout().strip()
  add_project_arguments('-nostdinc', '-idirafter', gcc_include_dir, language: 'c')

  # Override the 24Mhz external clock value.
  frequency = get_option('frequency')
  if frequency != 0
    add_project_arguments('-DOSC_CLOCK_FREQUENCY=' + frequency.to_string() + 'U',
                          language: 'c')
  endif

  # Console UART baud rate; the terminal on the other end has to match it.
  add_project_arguments('-DCONSOLE_BAUD=' + get_option('baud').to_string() + 'U',
                        language: 'c')

  # Platform the image is built for; each HAPS one emulates a subset of the SoC.
  add_project_arguments(
    '-DBUILD_PLATFORM_' + get_option('platform').to_upper().underscorify(),
    language: 'c')

  picolibc = subproject(
    'picolibc',
    default_options: [
      'multilib=false',        # required for picolibc_dep to exist
      'picocrt=false',         # own _start in src/arch/riscv/start.S
      'picocrt-lib=false',
      'semihost=false',
      'tests=false',
      'single-thread=true',    # no threads; drops stdio locking
      'thread-local-storage=false',
      'format-default=double', # FP printf (upstream default; explicit)
      'werror=false',          # HILT's werror=true would inherit otherwise
    ],
  )
  # Upstream exports 'picolibc_dep' (its own comment saying 'libc_dep' is stale).
  libc_dep = picolibc.get_variable('picolibc_dep')

  # Compiler builtins so the toolchain doesn't depend on libgcc.
  # See lib/compiler-rt/README.hilt for adding more
  compiler_rt_sources = files(
    'lib/compiler-rt/builtins/ashldi3.c',
    'lib/compiler-rt/builtins/ashrdi3.c',
    'lib/compiler-rt/builtins/divdi3.c',
    'lib/compiler-rt/builtins/lshrdi3.c',
    'lib/compiler-rt/builtins/moddi3.c',
    'lib/compiler-rt/builtins/udivdi3.c',
    'lib/compiler-rt/builtins/udivmoddi4.c',
    'lib/compiler-rt/builtins/umoddi3.c',
  )
  compiler_rt = static_library(
    'compiler_rt_builtins',
    compiler_rt_sources,
    dependencies: libc_dep,
    override_options: ['werror=false', 'warning_level=0'],
  )

  # The YMODEM receiver of the bootrom takes an image over the UART.
  ymodem_inc = include_directories('lib/ymodem', is_system: true)
  libymodem = static_library(
    'ymodem',
    'lib/ymodem/ymodem.c',
    include_directories: ymodem_inc,
    dependencies: [libc_dep],
  )
  libymodem_dep = declare_dependency(
    include_directories: ymodem_inc,
    link_with: libymodem,
  )

  # libfdt needs libc_dep for picolibc's headers.
  libfdt = static_library(
    'fdt',
    libfdt_sources,
    include_directories: libfdt_inc,
    dependencies: [libc_dep],
    # gcc 13.2 in gnu2x mode at -O2/-Os does not let unsigned char alias other
    # types (GCC PR 111884, fixed in 13.3). It warns about libfdt's byte swap
    # macros and can miscompile such code, so build libfdt with
    # -fno-strict-aliasing. This can be dropped once gcc >= 13.3.
    c_args: ['-fno-strict-aliasing'],
  )
  libfdt_dep = declare_dependency(
    include_directories: libfdt_inc,
    link_with: libfdt,
  )

  # Link to maskrom for bootrom and sram for first stage bootloader
  linker_variants = {
    'sram': {'TEXT_REGION': 'sram', 'DATA_REGION': 'sram',  'DATA_LMA_REGION': 'sram'},
    'rom': {'TEXT_REGION': 'rom', 'DATA_REGION': 'bootrom_sram', 'DATA_LMA_REGION': 'rom'},
  }

  build_info_c = vcs_tag(
    input: 'src/build_info.c.in',
    output: 'build_info.c',
    command: ['git', 'describe', '--always', '--dirty'],
  )

  sources = [
    'src/arch/riscv/header.S',
    'src/arch/riscv/start.S',
    'src/arch/riscv/handoff.S',
    'src/console.c',
    'src/drivers/serial/uart_8250.c',
    'src/drivers/serial/uart_dw_16550.c',
    'src/drivers/spi/dwc_ssi.c',
    'src/drivers/flash/spi_nor.c',
    'src/drivers/mmc/sdhci.c',
    'src/drivers/mmc/sd_card.c',
    'src/platform/atlantis.c',
    'src/platform/boot_settings.c',
    'src/platform/boot_info.c',
    'src/platform/reset.c',
    'src/platform/clock.c',
    'src/main.c',
    'src/timer.c',
    image_sources,
    block_sources,
    build_info_c,
  ]

  objcopy = find_program('objcopy')

  # The first stage bootloader image in sram image keeps the plain 'hilt' name.
  # The bootrom image is suffixed with _rom
  hilt_elf = {}
  hilt_bin = {}
  foreach variant, regions : linker_variants
    name = variant == 'sram' ? 'hilt' : 'hilt-' + variant

    linker_script = configure_file(
      input: 'linker/hilt.ld.in',
      output: 'hilt-' + variant + '.ld',
      configuration: regions,
    )

    # bootrom does not use fdt or fits.
    enable_fdt = variant == 'sram'
    # Both stages take images over the UART. Only the bootrom takes a SIMG.
    enable_uart_boot = true

    hilt_elf += {variant: executable(
      name + '.elf',
      sources,
      enable_fdt ? fit_sources : [],
      include_directories: hilt_inc,
      c_args: (enable_fdt ? ['-DENABLE_FDT'] : []) +
              (enable_uart_boot ? ['-DENABLE_UART_BOOT'] : []),
      # libfdt.a needs string functions from libc.a, so it links first.
      dependencies: (enable_fdt ? [libfdt_dep] : []) +
                    (enable_uart_boot ? [libymodem_dep] : []) +
                    [libc_dep],
      link_with: compiler_rt,
      link_args: [
        '-T' + linker_script.full_path(),
        '-Wl,-Map=' + name + '.map',
      ],
      link_depends: linker_script,
    )}

    # Raw binary: first 512 bytes are the .binary_header placeholder for simg
    hilt_bin += {variant: custom_target(
      name + '.bin',
      input: hilt_elf[variant],
      output: name + '.bin',
      command: [objcopy, '-O', 'binary', '@INPUT@', '@OUTPUT@'],
      build_by_default: true,
    )}
  endforeach

  custom_target(
    'hilt-rom.mem',
    input: [bin2hex, hilt_bin['rom']],
    output: ['hilt-rom_h.hex', 'hilt-rom_l.hex'],
    command: [python, '@INPUT0@', '@INPUT1@', '@OUTPUT0@', '@OUTPUT1@'],
    build_by_default: true,
  )

  # Placeholder for the runtime stage: loops on a wfi
  rcpu_runtime_elf = executable(
    'rcpu_runtime-placeholder.elf',
    'src/arch/riscv/runtime_placeholder.S',
  )

  rcpu_runtime = custom_target(
    'rcpu_runtime-placeholder.bin',
    input: rcpu_runtime_elf,
    output: 'rcpu_runtime-placeholder.bin',
    command: [objcopy, '-O', 'binary', '@INPUT@', '@OUTPUT@'],
  )

  # simg wrapped binary
  hilt_simg = custom_target(
    'hilt.simg',
    input: [mksimg, hilt_bin['sram']],
    output: 'hilt.simg',
    command: [python, '@INPUT0@', '@INPUT1@', '--patch-header', '-o', '@OUTPUT@'],
    build_by_default: true,
  )

  # The platform-fw FIT for the silicon, and one for the tt-atlantis QEMU, whose
  # placeholder differs in where cpl-fw loads to: QEMU does not model the CPL SRAM.
  platform_fw_option = get_option('platform-fw')
  platform_fw_fits = {}
  if platform_fw_option != ''
    # The FIT is used for both. The tests find the one for the QEMU by its name.
    platform_fw_fits += {
      'silicon': files(platform_fw_option),
      'qemu': custom_target(
        'platform-fw-qemu.fit',
        input: files(platform_fw_option),
        output: 'platform-fw-qemu.fit',
        command: ['cp', '@INPUT@', '@OUTPUT@'],
        build_by_default: true,
      ),
    }
  else
    # binman is only needed if the platform_fw.fit is not proided
    binman = find_program('binman')

    foreach target, name : {'silicon': 'platform-fw', 'qemu': 'platform-fw-qemu'}
      dts = 'tools/platform-fw-placeholder' + (target == 'qemu' ? '-qemu' : '') + '.dts'
      binman_dir = meson.current_build_dir() / name + '-binman'
      platform_fw_fits += {target: custom_target(
        name + '.fit',
        input: [dts, rcpu_runtime, 'src/arch/riscv/cplfw_data.bin'],
        output: name + '.fit',
        # binman names its output after the dts, platform-fw.fit
        command: [
          'sh', '-ec',
          'mkdir -p "$1" && cd "$1" && "$2" build -d "$3" -I "$4" -I "$5" -O . && cp platform-fw.fit "$6"',
          'binman', binman_dir, binman.full_path(),
          meson.current_source_dir() / dts,
          meson.current_build_dir(),
          meson.current_source_dir() / 'src/arch/riscv',
          meson.current_build_dir() / name + '.fit',
        ],
        build_by_default: true,
      )}
    endforeach
  endif

  # The ascalon-fw FIT is optional: its NOR slot is left erased without one.
  ascalon_fw_option = get_option('ascalon-fw')
  ascalon_fw = ascalon_fw_option != '' ? files(ascalon_fw_option) : []

  # Generate the entire NOR image, a 16MiB one and the SD card image, for the
  # silicon and for the QEMU. Use the layout information defined in
  # src/include/platform/layout.h, the same definitions used by the target. The
  # SD card is a GPT disk with a partition for each of the images, named and
  # sized from the definitions in layout.h.
  foreach target, suffix : {'silicon': '', 'qemu': '-qemu'}
    medium_images = [hilt_simg, platform_fw_fits[target]] + ascalon_fw
    custom_target(
      'nor' + suffix + '.img',
      input: [mknor, medium_images],
      output: 'nor' + suffix + '.img',
      command: [python, '@INPUT0@', '-o', '@OUTPUT@', medium_images],
      depend_files: files('src/include/platform/layout.h'),
      build_by_default: true,
    )
    # HAPs is 32MB and boards will be 16MiB. QEMU requires an image of the exact
    # size.
    custom_target(
      'nor-16m' + suffix + '.img',
      input: [mknor, medium_images],
      output: 'nor-16m' + suffix + '.img',
      command: [python, '@INPUT0@', '-s', '16M', '-o', '@OUTPUT@', medium_images],
      depend_files: files('src/include/platform/layout.h'),
      build_by_default: true,
    )
    custom_target(
      'sd' + suffix + '.img',
      input: [mksd, medium_images],
      output: 'sd' + suffix + '.img',
      command: [python, '@INPUT0@', '-o', '@OUTPUT@', medium_images],
      depend_files: [files('src/include/platform/layout.h'), mknor, mksimg],
      build_by_default: true,
    )
  endforeach
else
  # ---- host unit tests ----
  libfdt = static_library(
    'fdt',
    libfdt_sources,
    include_directories: libfdt_inc,
  )
  libfdt_dep = declare_dependency(
    include_directories: libfdt_inc,
    link_with: libfdt,
  )

  image_lib = static_library(
    'image',
    image_sources,
    fit_sources,
    include_directories: hilt_inc,
    c_args: ['-DENABLE_FDT'],
    dependencies: libfdt_dep,
  )

  test_simg = executable(
    'test_simg',
    'tests/host/test_simg.c',
    include_directories: hilt_inc,
    link_with: image_lib,
  )

  golden_payload = custom_target(
    'golden-payload.bin',
    output: 'golden-payload.bin',
    command: [
      python, '-c',
      'import sys; open(sys.argv[1], "wb").write(bytes(range(256)) * 37)',
      '@OUTPUT@',
    ],
  )

  # Generate a simg from the packing tool and test against parsing library
  golden_simg = custom_target(
    'golden.simg',
    input: [mksimg, golden_payload],
    output: 'golden.simg',
    command: [python, '@INPUT0@', '@INPUT1@', '--patch-header', '-o', '@OUTPUT@'],
  )

  test('simg', test_simg, args: [golden_simg])

  test_memcopy32 = executable(
    'test_memcopy32',
    'tests/host/test_memcopy32.c',
    include_directories: hilt_inc,
    link_with: image_lib,
  )

  test('memcopy32', test_memcopy32)

  test_crc32 = executable(
    'test_crc32',
    'tests/host/test_crc32.c',
    include_directories: hilt_inc,
    link_with: image_lib,
  )

  test('crc32', test_crc32)

  # The size that the YMODEM receiver takes from the header block
  test_ymodem_header = executable(
    'test_ymodem_header',
    ['tests/host/test_ymodem_header.c', 'lib/ymodem/ymodem.c'],
    include_directories: include_directories('lib/ymodem'),
  )

  test('ymodem_header', test_ymodem_header)

  # What the receiver drops from the line around an ACK
  test_ymodem_ack = executable(
    'test_ymodem_ack',
    ['tests/host/test_ymodem_ack.c', 'lib/ymodem/ymodem.c'],
    include_directories: include_directories('lib/ymodem'),
  )

  test('ymodem_ack', test_ymodem_ack)

  test_boot_image = executable(
    'test_boot_image',
    'tests/host/test_boot_image.c',
    include_directories: hilt_inc,
    c_args: ['-DENABLE_FDT'],
    dependencies: libfdt_dep,
    link_with: image_lib,
  )

  test('boot_image', test_boot_image, args: [golden_simg])

  test_fit = executable(
    'test_fit',
    'tests/host/test_fit.c',
    include_directories: hilt_inc,
    c_args: ['-DENABLE_FDT'],
    dependencies: libfdt_dep,
    link_with: image_lib,
  )

  test('fit', test_fit)

  block_lib = static_library(
    'block',
    block_sources,
    files('src/crc32.c'),
    include_directories: hilt_inc,
  )

  test_block = executable(
    'test_block',
    'tests/host/test_block.c',
    include_directories: hilt_inc,
    link_with: block_lib,
  )

  test('block', test_block)

  test_gpt = executable(
    'test_gpt',
    'tests/host/test_gpt.c',
    include_directories: hilt_inc,
    link_with: block_lib,
  )

  # Generate an SD card image from the packing tool and test against the
  # partition table parser
  golden_sd = custom_target(
    'golden-sd.img',
    input: [mksd, golden_simg],
    output: 'golden-sd.img',
    command: [python, '@INPUT0@', '-o', '@OUTPUT@', '@INPUT1@'],
    depend_files: [files('src/include/platform/layout.h'), mknor, mksimg],
  )

  test('gpt', test_gpt, args: [golden_sd, golden_simg])

  test_load_window = executable(
    'test_load_window',
    'tests/host/test_load_window.c',
    include_directories: hilt_inc,
    c_args: ['-DENABLE_FDT'],
    dependencies: libfdt_dep,
    link_with: image_lib,
  )

  # Exit status 77 skips the load tests if the target addresses cannot be mapped
  test('load_window', test_load_window)

  test_fit_stream = executable(
    'test_fit_stream',
    'tests/host/test_fit_stream.c',
    include_directories: hilt_inc,
    c_args: ['-DENABLE_FDT'],
    dependencies: libfdt_dep,
    link_with: image_lib,
  )

  test('fit_stream', test_fit_stream)

  # The same through the YMODEM receiver, as HILT receives a FIT over the UART
  test_fit_stream_ymodem = executable(
    'test_fit_stream_ymodem',
    ['tests/host/test_fit_stream_ymodem.c', 'lib/ymodem/ymodem.c'],
    include_directories: [hilt_inc, include_directories('lib/ymodem')],
    c_args: ['-DENABLE_FDT'],
    dependencies: libfdt_dep,
    link_with: image_lib,
  )

  test('fit_stream_ymodem', test_fit_stream_ymodem)

  # The placeholder platform-fw FITs, from their DTS, need binman
  binman = find_program('binman', required: false)
  if binman.found()
    # binman wants the runtime's blob to exist. Its contents do not matter here.
    runtime_stub = custom_target(
      'rcpu_runtime-placeholder.bin',
      output: 'rcpu_runtime-placeholder.bin',
      command: [python, '-c', 'import sys; open(sys.argv[1], "wb").write(bytes(range(256)) * 4)', '@OUTPUT@'],
    )
    host_fits = {}
    foreach name, dts : {
      'platform-fw': 'tools/platform-fw-placeholder.dts',
      'platform-fw-qemu': 'tools/platform-fw-placeholder-qemu.dts',
    }
      host_fits += {name: custom_target(
        name + '.fit',
        input: [dts, runtime_stub, 'src/arch/riscv/cplfw_data.bin'],
        output: name + '.fit',
        command: [
          'sh', '-ec',
          'mkdir -p "$1" && cd "$1" && "$2" build -d "$3" -I "$4" -I "$5" -O . && cp platform-fw.fit "$6"',
          'binman', meson.current_build_dir() / name + '-binman', binman.full_path(),
          meson.current_source_dir() / dts,
          meson.current_build_dir(),
          meson.current_source_dir() / 'src/arch/riscv',
          meson.current_build_dir() / name + '.fit',
        ],
      )}
    endforeach

    test_platform_fw_fit = executable(
      'test_platform_fw_fit',
      'tests/host/test_platform_fw_fit.c',
      include_directories: hilt_inc,
      c_args: ['-DENABLE_FDT'],
      dependencies: libfdt_dep,
      link_with: image_lib,
    )

    test(
      'platform_fw_fit',
      test_platform_fw_fit,
      args: [
        host_fits['platform-fw'],
        host_fits['platform-fw-qemu'],
        files('src/arch/riscv/cplfw_data.bin'),
      ],
    )
  endif
endif
