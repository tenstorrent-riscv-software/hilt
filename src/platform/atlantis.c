/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 */

#include <block/block.h>
#include <block/gpt.h>
#include <console.h>
#include <drivers/dwc_ssi.h>
#include <drivers/sd_card.h>
#include <drivers/sdhci.h>
#include <drivers/spi_nor.h>
#include <drivers/uart_dw_16550.h>
#include <errno.h>
#include <image/boot_image.h>
#include <image/load_window.h>
#include <image/simg.h>
#include <image/uart_boot.h>
#include <mmio.h>
#include <platform/atlantis.h>
#include <platform/boot_settings.h>
#include <platform/clock.h>
#include <platform/layout.h>
#include <platform/otp_options.h>
#include <platform/pinctrl.h>
#include <platform/reset.h>
#include <platform/soc_mmr.h>
#include <stdio.h>
#include <string.h>
#include <timer.h>
#include <util.h>

/*
 * __is_bootrom is set to 1 by linker script if this image is compiled for
 * maskrom. Use this to determine if the bootrom or SRAM image is running
 */
extern char __is_bootrom[] __attribute__((weak));

bool platform_atlantis_is_bootrom(void)
{
    return (uintptr_t)__is_bootrom != 0;
}

/*
 * Images to be loaded by the HILT bootrom. The SD partition is NULL: the first one in
 * use, as the mask ROM loads it.
 */
#define BOOTROM_HILT_IMAGE                   \
    {                                        \
        .name = "hilt",                      \
        .is_fit = false,                     \
        .simg.type = SIMG_PAYLOAD_HILT_BOOT, \
        .simg.exec = true,                   \
        .simg.domain = SIMG_DOMAIN_ZSBL,     \
        .load_addr = HILT_BOOT_LOAD_ADDR,    \
        .max_size = HILT_BOOT_MAX_SIZE,      \
        .nor_offset = HILT_BOOT_NOR_OFFSET,  \
        .sd_partition = NULL,                \
        .preloaded_entry = HILT_BOOT_LOAD_ADDR, \
    }

static const struct boot_image bootrom_images[] = {
    BOOTROM_HILT_IMAGE,
};

/*
 * FDT cannot be written before the image since the entry will be incorrect.
 * Setup buffer in hilt to store the FDT while parsing the image
 * */
#define PLATFORM_FW_FDT_MAX_SIZE 0x1000
static uint8_t fdt_buffer[PLATFORM_FW_FDT_MAX_SIZE] __attribute__((aligned(8)));

static bool platform_fw_load_ok(uint32_t addr, size_t size);

#define PLATFORM_FW_IMAGE                         \
    {                                             \
        .name = "platform-fw",                    \
        .is_fit = true,                           \
        .load_addr = (uintptr_t)fdt_buffer,       \
        .fdt_max_size = sizeof(fdt_buffer),       \
        .max_size = PLATFORM_FW_MAX_SIZE,         \
        .nor_offset = PLATFORM_FW_NOR_OFFSET,     \
        .sd_partition = PLATFORM_FW_SD_PARTITION, \
        .load_ok = platform_fw_load_ok,           \
        .preloaded_entry = RCPU_RUNTIME_ENTRY,    \
    }

/* Images to be loaded by the HILT boot stage */
static const struct boot_image fsbl_boot_images[] = {
    PLATFORM_FW_IMAGE,
    {
        .name = "ascalon-fw",
        .is_fit = true,
        .load_addr = (uintptr_t)fdt_buffer,
        .fdt_max_size = sizeof(fdt_buffer),
        .max_size = ASCALON_FW_MAX_SIZE,
        .nor_offset = ASCALON_FW_NOR_OFFSET,
        .sd_partition = ASCALON_FW_SD_PARTITION,
    },
};

/*
 * Over the UART the SRAM stage is sent the platform firmware FIT. The ascalon-fw
 * FIT is left out for now: where it may load to has not been decided, and an
 * image with no load_ok would be written anywhere in the address space. It is
 * added here with a load_ok once that is defined. NOR and SD still load it.
 */
static const struct boot_image fsbl_uart_images[] = {
    PLATFORM_FW_IMAGE,
};

const struct boot_image *platform_atlantis_boot_images(size_t *count)
{
    if (platform_atlantis_is_bootrom()) {
        /* The bootrom takes the HILT SIMG; the stage it runs takes the rest. */
        *count = sizeof(bootrom_images) / sizeof(bootrom_images[0]);
        return bootrom_images;
    }
    if (get_boot_mode() == SOC_RCPU_BOOT_MODE_SEL_UART) {
        *count = sizeof(fsbl_uart_images) / sizeof(fsbl_uart_images[0]);
        return fsbl_uart_images;
    }
    *count = sizeof(fsbl_boot_images) / sizeof(fsbl_boot_images[0]);
    return fsbl_boot_images;
}

#define UART0_BASE 0x48100000U
#define UART1_BASE 0x48110000U
#define QSPI0_BASE 0x4A000000U
#define SDIO0_BASE 0xB4020000U
#define SDIO1_BASE 0xB4030000U

/*
 * clock ceiling for the NOR flash. The bootrom uses 25MHz which is reduced to
 * 12MHz when in 24MHz NOCC mode. The FSBL can probably use 33MHz safely. Some
 * parts do not support 50MHz.
 */
#define QSPI_MAX_SCLK_HZ 25000000U
#define QSPI_FIFO_DEPTH  256

/* Default speed mode, which every SD card supports. */
#define SD_MAX_CLK_HZ 25000000U

/*
 * There are two firewalls, SMN and NoC. Each has 2 filters. By default
 * no traffic will be let through, filters must be enabled for the RCPU to
 * access DDR.
 */
#define SMN_FIREWALL_BASE  0x41010000U
#define NOCM_FIREWALL_BASE 0x41020000U

#define FIREWALL_FILTER_CONFIG(n)     ((n) * 0x20 + 0x00)
#define FIREWALL_FILTER_START_ADDR(n) ((n) * 0x20 + 0x08)
#define FIREWALL_FILTER_END_ADDR(n)   ((n) * 0x20 + 0x10)

/* Low word of the filter config */
#define FIREWALL_FILTER_CONFIG_READ_EN     BIT(0)
#define FIREWALL_FILTER_CONFIG_WRITE_EN    BIT(1)
#define FIREWALL_FILTER_CONFIG_ALLOW_NS    BIT(8)
#define FIREWALL_FILTER_CONFIG_ALLOW_BURST BIT(24)
/* High word of the filter config: the filter cannot be changed until reset */
#define FIREWALL_FILTER_CONFIG_HI_LOCKED BIT(31)

#define NUM_FIREWALLS 2U
#define NUM_FILTERS   2U
static const uintptr_t firewalls[NUM_FIREWALLS] = { SMN_FIREWALL_BASE,
                                                    NOCM_FIREWALL_BASE };

static void firewall_write64(uintptr_t addr, uint32_t lo, uint32_t hi)
{
    mmio_write32(addr, lo);
    mmio_write32(addr + 4, hi);
}

static bool firewall_filter_locked(uintptr_t base, unsigned int filter)
{
    return mmio_read32(base + FIREWALL_FILTER_CONFIG(filter) + 4) &
           FIREWALL_FILTER_CONFIG_HI_LOCKED;
}

/* Open the SMN and NoC-M firewalls to the whole address space and lock them: */
static int firewall_enable_access(void)
{
    uint32_t config = FIREWALL_FILTER_CONFIG_READ_EN | FIREWALL_FILTER_CONFIG_WRITE_EN |
                      FIREWALL_FILTER_CONFIG_ALLOW_BURST;
    unsigned int count = 0;

    for (unsigned int i = 0; i < NUM_FIREWALLS; i++) {
        for (unsigned int filter = 0; filter < NUM_FILTERS; filter++) {
            if (firewall_filter_locked(firewalls[i], filter)) {
                printf("%s firewall filter %u is already locked\n",
                       firewalls[i] == SMN_FIREWALL_BASE ? "SMN" : "NoC-M", filter);
                continue;
            }
            firewall_write64(firewalls[i] + FIREWALL_FILTER_START_ADDR(filter), 0, 0);
            firewall_write64(firewalls[i] + FIREWALL_FILTER_END_ADDR(filter), 0xffffffffU,
                             0xffffffffU);
            count++;
        }
        firewall_write64(firewalls[i] + FIREWALL_FILTER_CONFIG(0), config,
                         FIREWALL_FILTER_CONFIG_HI_LOCKED);
        firewall_write64(firewalls[i] + FIREWALL_FILTER_CONFIG(1),
                         config | FIREWALL_FILTER_CONFIG_ALLOW_NS,
                         FIREWALL_FILTER_CONFIG_HI_LOCKED);
    }

    printf("%d firewall filters enabled and locked\n", count);
    return 0;
}

/* Ungate SD host controller dev, take it out of reset and say a card is in. */
static void sdio0_enable(void)
{
    clock_hsio_set_cg_enable(HSIO_BLK_CG_SDIO0, true);
    reset_release_hsio(HSIO_BLK_RST_SDIO0);
    clock_sd_sys_cfg(MMR_HSIO_SDIO0_SYS_CFG);
}

static void sdio1_enable(void)
{
    clock_hsio_set_cg_enable(HSIO_BLK_CG_SDIO1, true);
    reset_release_hsio(HSIO_BLK_RST_SDIO1);
    clock_sd_sys_cfg(MMR_HSIO_SDIO1_SYS_CFG);
}

void clock_init(void)
{
    if (platform_atlantis_is_bootrom()) {
        /* The bootrom only enables the bare minimum */
        uint8_t mode = get_boot_mode();
        if (mode == SOC_RCPU_BOOT_MODE_SEL_NOR) {
            clock_lsio_set_cg_enable(SOC_LSIO_BLK_CG_QSPI, true);
            reset_release_lsio(SOC_LSIO_BLK_RST_QSPI);
        } else if (mode == SOC_RCPU_BOOT_MODE_SEL_SD) {
            /* Enable the HSIO in bypass to access the SD card. */
            clock_hsio_init(true, boot_settings_get_option(BOOT_OPTIONS_SD_HIGH_SPEED));
            sdio0_enable();
        }

        /* Enable OTP access from bootrom */
        clock_rcpu_set_cg_enable(SOC_RCPU_BLK_CG_OTP, true);
        reset_release_rcpu(SOC_RCPU_BLK_RST_OTP);
        return;
    }

    int rc = clock_lpddr_init(false);
    if (rc) {
        printf("Failure initializing the DDR clocks rc=%d\n", rc);
    }
    if (has_mm()) {
        rc = clock_mm_init(false);
        if (rc) {
            printf("Failure initializing the MM clocks rc=%d\n", rc);
        }
    }
    if (has_hsio()) {
        /* The HSIO runs from its PLL unless the boot settings ask for bypass. */
        rc = clock_hsio_init(boot_settings_get_option(BOOT_OPTIONS_HSIO_BYPASS),
                             boot_settings_get_option(BOOT_OPTIONS_SD_HIGH_SPEED));
        if (rc) {
            printf("Failure initializing the HSIO clocks rc=%d\n", rc);
        }
    }
    if (has_pcie()) {
        rc = clock_pcie_init(false);
        if (rc) {
            printf("Failure initializing the PCIE clocks rc=%d\n", rc);
        }
    }
    clock_device_init();

    rc = clock_asc_init();
    if (rc) {
        printf("Failure initializing the Ascalon clocks rc=%d\n", rc);
    }
}

static struct otp otp;

static bool otp_accessible(void)
{
    if (!has_otp()) {
        return false;
    }
    return clock_rcpu_cg_enabled(SOC_RCPU_BLK_CG_OTP) &&
           reset_rcpu_released(SOC_RCPU_BLK_RST_OTP);
}

static int otp_enable(void)
{
    if (!has_otp()) {
        return 0;
    }

    /* The RCPU clock is at its final rate by now, and the OTP clock with it. */
    return otp_init(&otp, OTP_BASE,
                    otp_clock_frequency(boot_settings_frequency(), is_haps()));
}

int platform_atlantis_init(void)
{
    int rcpu_rc = 0, nocc_rc = 0, rc = 0;

    time_init(rcpu_clock_frequency(boot_settings_frequency(), is_haps()));

    reset_release_bus(SOC_BUS_RSTN_NOCC_CLK);

    clock_lsio_set_cg_enable(SOC_LSIO_BLK_CG_UART0, true);
    reset_release_lsio(SOC_LSIO_BLK_RST_UART0);

    /*
     * Set up the RCPU and NOCC clocks prior to initializing the console.
     * Otherwise switching from bypass to PLL will require the UART to be
     * reinitialized.
     */
    if (!platform_atlantis_is_bootrom() &&
        !boot_settings_get_option(BOOT_OPTIONS_RCPU_BYPASS)) {
        /*
         * The RCPU and NOCC run from their PLLs unless the boot settings ask
         * for bypass. The bootrom image always leaves them in bypass.
         */
        if (otp_accessible()) {
            /*
             * If the previous stage brought the OTP out of reset, disable auto-refresh
             * prior to making clock changes
             */
            otp_refresh_disable(&otp, OTP_BASE);
        }
        rcpu_rc = clock_rcpu_init(boot_settings_frequency(), is_haps());
        nocc_rc = clock_nocc_init();
    }

    /* Set up the UART0 pins prior to starting the console. */
    pinctrl_uart0_init(IO_CTRL_MMR_BASE);

    /* Ignore failing uart_init for now until postcodes are added */
    uart_dw_16550_init(UART0_BASE,
                       uart_clock_frequency(boot_settings_frequency(), is_haps()),
                       boot_settings_baud());

    /*
     * Initialize the console even if uart_init failed to prevent printf()
     * from writing to address 0x0
     */
    console_init(UART0_BASE);

    /* Print the errors now that the UART is up */
    if (!boot_settings_valid()) {
        printf("The boot settings are not valid, using the defaults\n");
    }
    if (rcpu_rc) {
        printf("Failure initializing the RCPU clocks rc=%d\n", rcpu_rc);
    }
    if (nocc_rc) {
        printf("Failure initializing the NOCC clocks rc=%d\n", nocc_rc);
    }

    clock_init();

    /* All resets are released and clocks gates opened */
    rc = otp_enable();
    if (rc) {
        printf("Failure initializing the OTP rc=%d\n", rc);
    }

    if (platform_atlantis_is_bootrom()) {
        return 0;
    }

    firewall_enable_access();

    /* Set up the pins once the RCPU and LSIO blocks are out of reset */
    pinctrl_init(IO_CTRL_MMR_BASE);

    /* Enable UART1 for Ascalon */
    uart_dw_16550_init(UART1_BASE,
                       uart_clock_frequency(boot_settings_frequency(), is_haps()),
                       boot_settings_baud());

    return 0;
}

static int nor_init(struct dwc_ssi *ssi, struct spi_nor *nor)
{
    int rc;

    rc = dwc_ssi_init(ssi, QSPI0_BASE,
                      qspi_clock_frequency(boot_settings_frequency(), is_haps()),
                      QSPI_MAX_SCLK_HZ, QSPI_FIFO_DEPTH);
    if (rc) {
        return rc;
    }

    rc = spi_nor_init(nor, ssi);
    if (rc) {
        /* The controller is up even though no flash answered. */
        dwc_ssi_shutdown(ssi);
        return rc;
    }
    printf("Initialized %u MB NOR flash, JEDEC ID 0x%06x\n",
           (unsigned int)(nor->size >> 20), (unsigned int)nor->jedec_id);
    return 0;
}

/* Where an image is on a boot medium. */
struct image_source {
    const struct block_dev *dev;
    uint64_t offset; /* of the start of the image, in bytes */
    uint64_t size;   /* of the NOR slot or the partition, in bytes */
};

/* boot_image_read_fn that reads from a struct image_source. */
static int image_source_read(void *ctx, uint32_t off, void *buf, size_t len)
{
    const struct image_source *src = ctx;

    /* Do not read into whatever follows the slot or the partition. */
    if (off > src->size || len > src->size - off) {
        return -ERANGE;
    }
    return block_read(src->dev, src->offset + off, buf, len);
}

static struct dwc_ssi ssi;
static struct spi_nor nor;

/* NOR flash is a block device with blocks of one byte. */
static int nor_block_read(void *ctx, uint64_t lba, void *buf, size_t count)
{
    return spi_nor_read(ctx, (uint32_t)lba, buf, count);
}

static int load_image_nor(const struct boot_image *image, uint32_t *entry)
{
    int rc, shutdown_rc;
    static bool nor_initialized = false;
    struct block_dev dev = {
        .ctx = &nor,
        .block_size = 1,
        .read = nor_block_read,
    };
    struct image_source src = {
        .dev = &dev,
        .offset = image->nor_offset,
        .size = image->max_size,
    };

    if (!nor_initialized) {
        rc = nor_init(&ssi, &nor);
        if (rc) {
            printf("NOR init failed rc=%d\n", rc);
            return rc;
        }
        nor_initialized = true;
    }
    dev.blocks = nor.size;

    printf("%s: NOR offset 0x%x\n", image->name, (unsigned)image->nor_offset);
    rc = boot_image_load_image(image, &image_source_read, &src, entry);
    if (rc) {
        printf("failed to load boot_images from nor rc=%d\n", rc);
    }

    /* shutdown the QSPI controller even if the load failed */
    shutdown_rc = dwc_ssi_shutdown(&ssi);
    return rc ? rc : shutdown_rc;
}

static struct sdhci sdhci;
static struct sd_card sd_card;

/* For block_read() to read the blocks that an image only partly covers. */
static uint8_t sd_bounce[SD_BLOCK_SIZE];

static int sd_block_read(void *ctx, uint64_t lba, void *buf, size_t count)
{
    return sd_card_read_blocks(ctx, lba, buf, count);
}

static int sd_init_dev(struct sdhci *host, struct sd_card *card, unsigned int dev)
{
    int rc;
    uint32_t base;

    if (dev == 0) {
        base = SDIO0_BASE;
    } else if (dev == 1) {
        base = SDIO1_BASE;
    } else {
        return -EINVAL;
    }

    rc = sdhci_init(host, base,
                    sdio_clock_frequency(boot_settings_frequency(), is_haps(), dev));
    if (rc) {
        return rc;
    }

    /*
     * Read one block per command (CMD17) unless the boot settings ask for
     * multiple block reads (CMD18).
     */
    rc = sd_card_init(card, host, SD_MAX_CLK_HZ,
                      boot_settings_get_option(BOOT_OPTIONS_SD_MULTIBLOCK)
                          ? SD_CARD_MAX_BLOCKS_PER_CMD
                          : 1);
    if (rc) {
        /* The controller is up even though no card answered. */
        sdhci_shutdown(host);
    }
    return rc;
}

/*
 * Set up the card on SDIO0, or failing that on SDIO1. On success *dev is the
 * number of the controller the card is on.
 */
static int sd_init(struct sdhci *host, struct sd_card *card, unsigned int *dev)
{
    unsigned int d = 0;
    int rc;

    rc = sd_init_dev(host, card, d);
    if (rc) {
        printf("SDIO0 init failed rc=%d, trying SDIO1\n", rc);
        d = 1;
        /* The bootrom only enables SDIO0, and nothing does if HSIO was off. */
        sdio1_enable();
        rc = sd_init_dev(host, card, d);
    }
    if (rc) {
        return rc;
    }
    *dev = d;
    printf("Initialized %u MB SD card on SDIO%u, %u Hz clock, up to %u blocks per read command\n",
           (unsigned int)(card->blocks >> 11), d, (unsigned int)host->clk_hz,
           (unsigned int)card->max_blocks);
    return 0;
}

/* Find the partition of an image through the partition table of the card. */
static int sd_find_image(const struct boot_image *image, const struct block_dev *dev,
                         struct image_source *src)
{
    struct gpt_partition part;
    struct gpt gpt;
    int rc;

    rc = gpt_open(&gpt, dev);
    if (rc) {
        printf("no valid GPT on the SD card rc=%d\n", rc);
        return rc;
    }
    if (gpt.backup) {
        printf("primary GPT is not valid, using the backup\n");
    }

    if (image->sd_partition) {
        rc = gpt_find_partition(&gpt, image->sd_partition, &part);
    } else {
        rc = gpt_first_partition(&gpt, &part);
    }
    if (rc) {
        printf("%s: no usable SD partition (%s) rc=%d\n", image->name,
               image->sd_partition ? image->sd_partition : "first in use", rc);
        return rc;
    }

    /* Partitions are numbered from 1, as partitioning tools have them. */
    printf("%s: SD partition %u, %llu blocks at block %llu\n", image->name,
           (unsigned)part.index + 1, (unsigned long long)part.blocks,
           (unsigned long long)part.first_lba);
    src->dev = dev;
    src->offset = part.first_lba * SD_BLOCK_SIZE;
    src->size = part.blocks * SD_BLOCK_SIZE;
    return 0;
}

static int load_image_sd(const struct boot_image *image, uint32_t *entry)
{
    int rc, shutdown_rc;
    unsigned int sdio;
    struct image_source src;
    struct block_dev dev = {
        .ctx = &sd_card,
        .block_size = SD_BLOCK_SIZE,
        .bounce = sd_bounce,
        .read = sd_block_read,
    };

    /* Shutting the controller down powers the card off, so start over. */
    rc = sd_init(&sdhci, &sd_card, &sdio);
    if (rc) {
        printf("SD init failed rc=%d\n", rc);
        return rc;
    }
    dev.blocks = sd_card.blocks;

    rc = sd_find_image(image, &dev, &src);
    if (!rc) {
        rc = boot_image_load_image(image, &image_source_read, &src, entry);
        if (rc) {
            printf("failed to load boot_images from SDIO%u rc=%d\n", sdio, rc);
        }
    }

    /* shutdown the SD controller even if the load failed */
    shutdown_rc = sdhci_shutdown(&sdhci);
    return rc ? rc : shutdown_rc;
}

/* Bounds of the RCPU SRAM images can be loaded into: [start, end) */
extern char __avail_sram_start[] __attribute__((weak));
extern char __avail_sram_end[] __attribute__((weak));

/*
 * Where platform firmware may be loaded to: the SRAM HILT is not using, and
 * the CPL SRAM. An image must fit entirely in one of them. DDR is not one: it
 * is not written until the platform says where, and when it is ready. This
 * applies to the boot media as well as the UART.
 *
 * The CPL SRAM takes 8, 16 and 32 bit accesses, so an image may be written to
 * it at any alignment, by whatever copies it, with no word buffering.
 */
static bool platform_fw_load_ok(uint32_t addr, size_t size)
{
    const struct load_window windows[] = {
        {
            .base = (uint32_t)(uintptr_t)__avail_sram_start,
            .size =
                (uint32_t)((uintptr_t)__avail_sram_end - (uintptr_t)__avail_sram_start),
        },
        { .base = CPL_SRAM_BASE, .size = CPL_SRAM_SIZE },
    };

    return load_windows_ok(windows, sizeof(windows) / sizeof(windows[0]), addr, size);
}

/* Take the image over the UART0, which is the console too. */
static int load_image_uart(const struct boot_image *image, uint32_t *entry)
{
    const struct uart_boot cfg = {
        .uart = UART0_BASE,
        .sram_start = (uintptr_t)__avail_sram_start,
        .sram_end = (uintptr_t)__avail_sram_end,
        .simg = platform_atlantis_is_bootrom(),
    };

    return boot_image_load_uart(image, &cfg, entry);
}

int platform_atlantis_load_boot_image(const struct boot_image *image, uint32_t *entry)
{
    int rc;
    if (!image || !entry) {
        return -EINVAL;
    }

    if (boot_settings_get_option(BOOT_OPTIONS_BYPASS_LOAD_IMAGES)) {
        printf("%s: not loaded, assuming it is already in memory\n", image->name);
        *entry = image->preloaded_entry;
        return 0;
    }

    if (otp_secure_boot_enabled(&otp)) {
        printf("Secure boot is not supported\n");
    }

    switch (get_boot_mode()) {
    case SOC_RCPU_BOOT_MODE_SEL_NOR:
        rc = load_image_nor(image, entry);
        break;
    case SOC_RCPU_BOOT_MODE_SEL_SD:
        rc = load_image_sd(image, entry);
        break;
    case SOC_RCPU_BOOT_MODE_SEL_UART:
        rc = load_image_uart(image, entry);
        break;
    default:
        rc = -EINVAL;
        break;
    }

    if (*entry < (uintptr_t)__avail_sram_start || *entry >= (uintptr_t)__avail_sram_end) {
        /* Zero out the entry if it is not from within available rcpu sram */
        *entry = 0;
    }

    return rc;
}
