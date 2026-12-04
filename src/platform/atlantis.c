/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 */

#include <platform/atlantis.h>
#include <errno.h>
#include <mmio.h>
#include <stdio.h>
#include <string.h>
#include <timer.h>
#include <drivers/uart_dw_16550.h>
#include <drivers/dwc_ssi.h>
#include <drivers/spi_nor.h>
#include <drivers/sdhci.h>
#include <drivers/sd_card.h>
#include <console.h>
#include <block/block.h>
#include <block/gpt.h>
#include <image/boot_image.h>
#include <image/simg.h>
#include <platform/layout.h>
#include <platform/settings_table.h>

#define MMR_SOC_PLL_RCPU_CFG             0x000
#define MMR_SOC_PLL_NOCC_CFG             0x004
#define MMR_SOC_NOCC_CLK_CFG             0x008
#define MMR_SOC_RCPU_DIV_CFG             0x00C
/* reserved 0x10 */
#define MMR_SOC_RCPU_BLK_CG              0x014
#define MMR_SOC_LSIO_BLK_CG              0x018
#define   SOC_LSIO_BLK_CG_QSPI           (1U << 0)
#define   SOC_LSIO_BLK_CG_I2C0           (1U << 1)
#define   SOC_LSIO_BLK_CG_I2C1           (1U << 2)
#define   SOC_LSIO_BLK_CG_I2C2           (1U << 3)
#define   SOC_LSIO_BLK_CG_I2C3           (1U << 4)
#define   SOC_LSIO_BLK_CG_I2C4           (1U << 5)
#define   SOC_LSIO_BLK_CG_UART0          (1U << 6)
#define   SOC_LSIO_BLK_CG_UART1          (1U << 7)
#define   SOC_LSIO_BLK_CG_UART2          (1U << 8)
#define   SOC_LSIO_BLK_CG_UART3          (1U << 9)
#define   SOC_LSIO_BLK_CG_UART4          (1U << 10)
#define   SOC_LSIO_BLK_CG_SPI0           (1U << 11)
#define   SOC_LSIO_BLK_CG_SPI1           (1U << 12)
#define   SOC_LSIO_BLK_CG_SPI2           (1U << 13)
#define   SOC_LSIO_BLK_CG_SPI3           (1U << 14)
#define   SOC_LSIO_BLK_CG_GPIO           (1U << 15)
#define   SOC_LSIO_BLK_CG_CAN0           (1U << 17)
#define   SOC_LSIO_BLK_CG_CAN1           (1U << 18)
#define   SOC_LSIO_BLK_CG_I2S0           (1U << 19)
#define   SOC_LSIO_BLK_CG_I2S1           (1U << 20)
#define MMR_SOC_RCPU_BLK_RST             0x01C
#define MMR_SOC_LSIO_BLK_RST             0x020
#define   SOC_LSIO_BLK_RST_QSPI          (1U << 0)
#define   SOC_LSIO_BLK_RST_I2C0          (1U << 1)
#define   SOC_LSIO_BLK_RST_I2C1          (1U << 2)
#define   SOC_LSIO_BLK_RST_I2C2          (1U << 3)
#define   SOC_LSIO_BLK_RST_I2C3          (1U << 4)
#define   SOC_LSIO_BLK_RST_I2C4          (1U << 5)
#define   SOC_LSIO_BLK_RST_UART0         (1U << 6)
#define   SOC_LSIO_BLK_RST_UART1         (1U << 7)
#define   SOC_LSIO_BLK_RST_UART2         (1U << 8)
#define   SOC_LSIO_BLK_RST_UART3         (1U << 9)
#define   SOC_LSIO_BLK_RST_UART4         (1U << 10)
#define   SOC_LSIO_BLK_RST_SPI0          (1U << 11)
#define   SOC_LSIO_BLK_RST_SPI1          (1U << 12)
#define   SOC_LSIO_BLK_RST_SPI2          (1U << 13)
#define   SOC_LSIO_BLK_RST_SPI3          (1U << 14)
#define   SOC_LSIO_BLK_RST_GPIO          (1U << 15)
#define   SOC_LSIO_BLK_RST_CAN0          (1U << 17)
#define   SOC_LSIO_BLK_RST_CAN1          (1U << 18)
#define   SOC_LSIO_BLK_RST_I2S0          (1U << 19)
#define   SOC_LSIO_BLK_RST_I2S1          (1U << 20)
#define MMR_SOC_GLOBAL_SOFT_RST          0x024
#define MMR_SOC_RCPU_BOOT_ADDR           0x028
#define MMR_SOC_RCPU_MTVEC_ADDR          0x02C
#define MMR_SOC_ATE_TEST_MODE            0x030
#define MMR_SOC_MEM_INTLV_MODE           0x034
#define MMR_SOC_RCPU_RADDR_EXT           0x038
#define MMR_SOC_RCPU_WADDR_EXT           0x03C
/* reserved 0x40 */
#define MMR_SOC_DMA0_HS_SEL0             0x044
#define MMR_SOC_DMA0_HS_SEL1             0x048
#define MMR_SOC_DMA0_HS_SEL2             0x04C
#define MMR_SOC_DMA0_HS_SEL3             0x050
#define MMR_SOC_DMA1_HS_SEL0             0x054
#define MMR_SOC_DMA1_HS_SEL1             0x058
#define MMR_SOC_DMA1_HS_SEL2             0x05C
#define MMR_SOC_DMA1_HS_SEL3             0x060
#define MMR_SOC_RCPU_BLK_RSTN_CTRL       0x064
#define MMR_SOC_LSIO_BLK_RSTN_CTRL       0x068
#define MMR_SOC_RCPU_BLK_RSTN_STS        0x06C
#define MMR_SOC_LSIO_BLK_RSTN_STS        0x070
#define MMR_SOC_QSPI_CTRL                0x074
/* reserved 0x78 */
#define MMR_SOC_RCPU_TIMEOUT             0x07C
#define MMR_SOC_TRNG_EXT_CTRL            0x080
#define MMR_SOC_SPACC_CTRL               0x084
#define MMR_SOC_MISC_OTP_STATUS          0x088
#define MMR_SOC_CAN_FD_ENABLE            0x08C
#define MMR_SOC_CAN_ERROR_COUNT          0x090
#define MMR_SOC_SPI_STATUS               0x094
/* reserved 0x98-0x100 */
#define MMR_SOC_PLL_INT_STA              0x104
/* reserved 0x108 */
#define MMR_SOC_RCPU_AUX_DBG0            0x10C
#define MMR_SOC_RCPU_AUX_DBG1            0x110
#define MMR_SOC_RCPU_AUX_DBG2            0x114
#define MMR_SOC_RCPU_AUX_DBG3            0x118
#define MMR_SOC_PLL_RCPU_EN              0x11C
#define MMR_SOC_PLL_NOCC_EN              0x120
#define MMR_SOC_PLL_MM_EN                0x124
#define MMR_SOC_PLL1_MM_EN               0x128
#define MMR_SOC_PLL_HSIO_EN              0x12C
#define MMR_SOC_PLL_LPDDR0_EN            0x130
#define MMR_SOC_PLL_LPDDR1_EN            0x134
#define MMR_SOC_PLL_PCIE_EN              0x138
#define MMR_SOC_PLL_I2S_EN               0x13C
/* reserved 0x140-0x15C */
#define MMR_SOC_VERSION_ID               0x160
#define MMR_SOC_CHIP_ID                  0x164
/* reserved 0x168-0x198 */
#define MMR_SOC_PLL_MM_CFG               0x19C
#define MMR_SOC_PLL_HSIO_CFG             0x1A0
#define MMR_SOC_PLL_LPDDR0_CFG           0x1A4
#define MMR_SOC_PLL_LPDDR1_CFG           0x1A8
#define MMR_SOC_PLL_PCIE_CFG             0x1AC
#define MMR_SOC_RCPU_BOOT_MODE           0x1B0
#define   SOC_RCPU_BOOT_MODE_RESET_STATUS_MASK          (0xFU << 0)
#define   SOC_RCPU_BOOT_MODE_RESET_STATUS_SHIFT         0
#define   SOC_RCPU_BOOT_MODE_STATUS_POR                 0
#define   SOC_RCPU_BOOT_MODE_STATUS_RESETN              1
#define   SOC_RCPU_BOOT_MODE_STATUS_WDT0                2
#define   SOC_RCPU_BOOT_MODE_STATUS_WDT1                3
#define   SOC_RCPU_BOOT_MODE_STATUS_GLOBAL_SOFT_RESET   4
#define   SOC_RCPU_BOOT_MODE_STATUS_RCPU_SOFT_RESET     5
#define   SOC_RCPU_BOOT_MODE_STATUS_NDM_RESET           6
#define   SOC_RCPU_BOOT_MODE_BOOT_SEL_MASK              (0x3U << 4)
#define   SOC_RCPU_BOOT_MODE_BOOT_SEL_SHIFT             4
#define   SOC_RCPU_BOOT_MODE_SEL_UART                   0
#define   SOC_RCPU_BOOT_MODE_SEL_NOR                    1
#define   SOC_RCPU_BOOT_MODE_SEL_SD                     2
#define   SOC_RCPU_BOOT_MODE_SEL_INVALID                3
#define MMR_SOC_RCPU_PLL_FRAC            0x1B4
#define MMR_SOC_NOCC_PLL_FRAC            0x1B8
#define MMR_SOC_HSIO_PLL_FRAC            0x1BC
#define MMR_SOC_LPDDR0_PLL_FRAC          0x1C0
#define MMR_SOC_LPDDR1_PLL_FRAC          0x1C4
#define MMR_SOC_PCIE_PLL_FRAC            0x1C8
#define MMR_SOC_MM_PLL_FRAC              0x1CC
#define MMR_SOC_MM_PLL1_FRAC             0x1D0
/* reserved 0x1D4-0x1F0 */
#define MMR_SOC_PLL_I2S_CFG              0x1F4
#define MMR_SOC_I2S_DIV_CFG              0x1F8
#define MMR_SOC_BUS_CG                   0x1FC
#define   SOC_BUS_CG_NOCC                (1U << 0)
#define   SOC_BUS_CG_PCIE                (1U << 1)
#define   SOC_BUS_CG_MM                  (1U << 2)
#define   SOC_BUS_CG_HSIO                (1U << 3)
#define   SOC_BUS_CG_DDRC0               (1U << 4)
#define   SOC_BUS_CG_DDRC1               (1U << 5)
#define   SOC_BUS_CG_MM_BUS1             (1U << 6)
#define   SOC_BUS_CG_I2S                 (1U << 8)
#define MMR_SOC_BUS_RSTN                 0x200
#define   SOC_BUS_RSTN_NOCC_CLK          (1U << 0)
#define   SOC_BUS_RSTN_PCIE_CLK          (1U << 1)
#define   SOC_BUS_RSTN_MM_CLK            (1U << 2)
#define   SOC_BUS_RSTN_HSIO_CLK          (1U << 3)
#define   SOC_BUS_RSTN_DDRC0_CLK         (1U << 4)
#define   SOC_BUS_RSTN_DDRC1_CLK         (1U << 5)
#define   SOC_BUS_RSTN_NOCC_CLK_STATUS   (1U << 16)
#define   SOC_BUS_RSTN_PCIE_CLK_STATUS   (1U << 17)
#define   SOC_BUS_RSTN_MM_CLK_STATUS     (1U << 18)
#define   SOC_BUS_RSTN_HSIO_CLK_STATUS   (1U << 19)
#define   SOC_BUS_RSTN_DDRC0_CLK_STATUS  (1U << 20)
#define   SOC_BUS_RSTN_DDRC1_CLK_STATUS  (1U << 21)
#define MMR_SOC_I2S_PLL_TEST_CFG         0x204
#define MMR_SOC_I2S_PLL_SKEW_CFG         0x208
#define MMR_SOC_RCPU_PLL_TEST_CFG        0x20C
#define MMR_SOC_RCPU_PLL_SKEW_CFG        0x210
#define MMR_SOC_NOCC_PLL_TEST_CFG        0x214
#define MMR_SOC_NOCC_PLL_SKEW_CFG        0x218
#define MMR_SOC_HSIO_PLL_TEST_CFG        0x21C
#define MMR_SOC_HSIO_PLL_SKEW_CFG        0x220
#define MMR_SOC_PCIE_PLL_TEST_CFG        0x224
#define MMR_SOC_PCIE_PLL_SKEW_CFG        0x228
#define MMR_SOC_MM_PLL_TEST_CFG          0x22C
#define MMR_SOC_MM_PLL_SKEW_CFG          0x230
#define MMR_SOC_LPDDR0_PLL_TEST_CFG      0x234
#define MMR_SOC_LPDDR0_PLL_SKEW_CFG      0x238
#define MMR_SOC_LPDDR1_PLL_TEST_CFG      0x23C
#define MMR_SOC_LPDDR1_PLL_SKEW_CFG      0x240
#define MMR_SOC_RCPU_SOFT_RST            0x244
#define MMR_SOC_RCPU_SOURCE_ID           0x248
/* reserved 0x24C-0x260 */
#define MMR_SOC_NOCC_PMU_STATUS_0        0x264
#define MMR_SOC_NOCC_PMU_STATUS_1        0x268
#define MMR_SOC_DMA0_M0_USER             0x26C
#define MMR_SOC_DMA0_M1_USER             0x270
#define MMR_SOC_DMA1_M0_USER             0x274
#define MMR_SOC_DMA1_M1_USER             0x278
#define MMR_SOC_RCPU_USER                0x27C
#define MMR_SOC_SPACC_M_REQUSER          0x280
/* reserved 0x284-0x2A0 */
#define MMR_SOC_PLL1_MM_CFG              0x2A4
#define MMR_SOC_MM_PLL1_TEST_CFG         0x2A8
#define MMR_SOC_MM_PLL1_SKEW_CFG         0x2AC
#define MMR_SOC_LSIO_PMU_STATUS_0        0x2B0
#define MMR_SOC_LSIO_PMU_STATUS_1        0x2B4
/* reserved 0x2B8-0x2FC */
#define MMR_SOC_APLIC_BLK_RST            0x300
/* reserved 0x304-0x3FC */
#define MMR_SOC_DFD_TOP_CTRL             0x400
#define MMR_SOC_DFD_TOP_ASC_OCC          0x404
#define MMR_SOC_DFD_TOP_APLIC_OCC        0x408
#define MMR_SOC_DFD_TOP_PCIE_IOMMU_OCC   0x40C
#define MMR_SOC_DFD_TOP_MM_IOMMU_OCC     0x410
#define MMR_SOC_DFD_TOP_HSIO_IOMMU_OCC   0x414

#define SOC_MMR_BASE    0x40000000

#define CLOCK_GATE_DELAY_US 1000

static uint32_t soc_mmr_read(unsigned int reg)
{
    return mmio_read32(SOC_MMR_BASE + reg);
}

static void soc_mmr_write(unsigned int reg, uint32_t val)
{
    mmio_write32(SOC_MMR_BASE + reg, val);
}

static void soc_nocc_bus_reset_release(void)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_BUS_RSTN);
    soc_mmr_write(MMR_SOC_BUS_RSTN, reg | SOC_BUS_RSTN_NOCC_CLK);
}

static void soc_lsio_reset_release(uint32_t mask)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_LSIO_BLK_RST);
    soc_mmr_write(MMR_SOC_LSIO_BLK_RST, reg | mask);
}

static void soc_lsio_set_cg_enable(uint32_t mask, bool enable)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_LSIO_BLK_CG);
    if (enable) {
        reg |= mask;
    } else {
        reg &= ~mask;
    }
    soc_mmr_write(MMR_SOC_LSIO_BLK_CG, reg);
    udelay(CLOCK_GATE_DELAY_US);
}

/*
 * __is_bootrom is set to 1 by linker script if this image is compiled for
 * maskrom. Use this to determine if the bootrom or SRAM image is running
 */
extern char __is_bootrom[] __attribute__((weak));

bool platform_atlantis_is_bootrom(void)
{
    return (uintptr_t)__is_bootrom != 0;
}

/* Images to be loaded by the HILT bootrom. */
static const struct boot_image bootrom_images[] = {
    {
        .name = "hilt",
        .is_fit = false,
        .simg.type = SIMG_PAYLOAD_HILT_BOOT,
        .simg.exec = true,
        .simg.domain = SIMG_DOMAIN_ZSBL,
        .load_addr = HILT_BOOT_LOAD_ADDR,
        .max_size = HILT_BOOT_MAX_SIZE,
        .nor_offset = HILT_BOOT_NOR_OFFSET,
        /* From the first partition in use, as the mask ROM loads it. */
        .sd_partition = NULL,
    },
};

/*
 * FDT cannot be written before the image since the entry will be incorrect.
 * Setup buffer in hilt to store the FDT while parsing the image
 * */
#define PLATFORM_FW_FDT_MAX_SIZE 0x1000
static uint8_t fdt_buffer[PLATFORM_FW_FDT_MAX_SIZE] __attribute__((aligned(8)));

/* Images to be loaded by the HILT boot stage */
static const struct boot_image fsbl_boot_images[] = {
    {
        .name = "platform-fw",
        .is_fit = true,
        .load_addr = (uintptr_t)fdt_buffer,
        .fdt_max_size = sizeof(fdt_buffer),
        .max_size = PLATFORM_FW_MAX_SIZE,
        .nor_offset = PLATFORM_FW_NOR_OFFSET,
        .sd_partition = PLATFORM_FW_SD_PARTITION,
    },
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

const struct boot_image *platform_atlantis_boot_images(size_t *count)
{
    if (platform_atlantis_is_bootrom()) {
        *count = sizeof(bootrom_images) / sizeof(bootrom_images[0]);
        return bootrom_images;
    }
    *count = sizeof(fsbl_boot_images) / sizeof(fsbl_boot_images[0]);
    return fsbl_boot_images;
}

#if defined(BUILD_PLATFORM_HAPS_BOOT)
#define PLATFORM_TYPE PLATFORM_HAPS_BOOT
#elif defined(BUILD_PLATFORM_HAPS_PCIE)
#define PLATFORM_TYPE PLATFORM_HAPS_PCIE
#else
#define PLATFORM_TYPE PLATFORM_SILICON
#endif

#ifndef OSC_CLOCK_FREQUENCY
#define OSC_CLOCK_FREQUENCY          (24 * 1000000) /* Default to 24MHz */
#endif

/* Default to 9600 for now, will override based on efuse value */
#ifndef CONSOLE_BAUD
#define CONSOLE_BAUD 9600U
#endif

/*
 * Linked at RCPU_BOOT_SETTINGS_OFFSET in the image, see linker/hilt.ld.in.
 * hilt should read this table to determine settings to use and not depend on
 * compile time options. This table may be changed after building.
 */
static const volatile struct settings_table_init boot_settings
    __attribute__((section(".boot_settings"), used)) = {
    .platform  = PLATFORM_TYPE,
    .baud      = CONSOLE_BAUD,
    .frequency = OSC_CLOCK_FREQUENCY,
};

uintptr_t platform_atlantis_boot_settings(void)
{
    /* Only the boot stage passes settings on, to the runtime stage */
    if (platform_atlantis_is_bootrom()) {
        return 0;
    }
    return (uintptr_t)&boot_settings;
}

const char *platform_atlantis_platform_name(void)
{
    switch (boot_settings.platform) {
    case PLATFORM_HAPS_BOOT:
        return "HAPS boot";
    case PLATFORM_HAPS_PCIE:
        return "HAPS PCIe";
    case PLATFORM_SILICON:
        return "silicon";
    default:
        return "unknown";
    }
}

static uint64_t uart_clock_frequency(void)
{
    return boot_settings.frequency;
}

static uint64_t rcpu_clock_frequency(void)
{
    return boot_settings.frequency;
}

/* The QSPI reference clock is the NOCC clock. */
static uint64_t qspi_clock_frequency(void)
{
    return boot_settings.frequency;
}

/*
 * The SD clock is divided from the HSIO card clock. The bootrom leaves the
 * HSIO clocks in bypass on an SD boot, which makes it the oscillator.
 */
static uint64_t sdio_clock_frequency(void)
{
    return boot_settings.frequency;
}

#define UART0_BASE 0x48100000U
#define QSPI0_BASE 0x4A000000U
#define SDIO0_BASE 0xB4020000U

/*
 * clock ceiling for the NOR flash. The bootrom uses 25MHz which is reduced to
 * 12MHz when in 24MHz NOCC mode. The FSBL can probably use 33MHz safely. Some
 * parts do not support 50MHz.
 */
#define QSPI_MAX_SCLK_HZ 25000000U
#define QSPI_FIFO_DEPTH  256

/* Default speed mode, which every SD card supports. */
#define SD_MAX_CLK_HZ    25000000U

static uint32_t get_boot_mode(void)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_RCPU_BOOT_MODE);
    return (reg & SOC_RCPU_BOOT_MODE_BOOT_SEL_MASK) >>
           SOC_RCPU_BOOT_MODE_BOOT_SEL_SHIFT;
}

static uint32_t get_boot_cause(void)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_RCPU_BOOT_MODE);
    return (reg & SOC_RCPU_BOOT_MODE_RESET_STATUS_MASK) >>
           SOC_RCPU_BOOT_MODE_RESET_STATUS_SHIFT;
}

const char *platform_atlantis_boot_mode_name(void)
{
    switch (get_boot_mode()) {
    case SOC_RCPU_BOOT_MODE_SEL_UART:
        return "UART";
    case SOC_RCPU_BOOT_MODE_SEL_NOR:
        return "NOR";
    case SOC_RCPU_BOOT_MODE_SEL_SD:
        return "SD";
    default:
        return "invalid";
    }
}

const char *platform_atlantis_boot_cause_name(void)
{
    switch (get_boot_cause()) {
    case SOC_RCPU_BOOT_MODE_STATUS_POR:
        return "power on";
    case SOC_RCPU_BOOT_MODE_STATUS_RESETN:
        return "external reset";
    case SOC_RCPU_BOOT_MODE_STATUS_WDT0:
        return "watchdog 0";
    case SOC_RCPU_BOOT_MODE_STATUS_WDT1:
        return "watchdog 1";
    case SOC_RCPU_BOOT_MODE_STATUS_GLOBAL_SOFT_RESET:
        return "global soft reset";
    case SOC_RCPU_BOOT_MODE_STATUS_RCPU_SOFT_RESET:
        return "RCPU soft reset";
    case SOC_RCPU_BOOT_MODE_STATUS_NDM_RESET:
        return "RCPU debug reset";
    default:
        return "unknown";
    }
}

int platform_atlantis_init(void)
{
    time_init(rcpu_clock_frequency());

    soc_nocc_bus_reset_release();

    soc_lsio_set_cg_enable(SOC_LSIO_BLK_CG_UART0, true);
    soc_lsio_reset_release(SOC_LSIO_BLK_RST_UART0);

    /* Ignore failing uart_init for now until postcodes are added */
    uart_dw_16550_init(UART0_BASE, uart_clock_frequency(), boot_settings.baud);

    /*
     * Initialize the console even if uart_init failed to prevent printf()
     * from writing to address 0x0
     */
    console_init(UART0_BASE);

    /* The bootrom has already done this on a NOR boot; repeating it is harmless. */
    if (get_boot_mode() == SOC_RCPU_BOOT_MODE_SEL_NOR) {
        soc_lsio_set_cg_enable(SOC_LSIO_BLK_CG_QSPI, true);
        soc_lsio_reset_release(SOC_LSIO_BLK_RST_QSPI);
    }

    return 0;
}

static int nor_init(struct dwc_ssi *ssi, struct spi_nor *nor)
{
    int rc;

    rc = dwc_ssi_init(ssi, QSPI0_BASE, qspi_clock_frequency(),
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
    uint64_t offset;  /* of the start of the image, in bytes */
    uint64_t size;    /* of the NOR slot or the partition, in bytes */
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

static int sd_init(struct sdhci *host, struct sd_card *card)
{
    int rc;

    rc = sdhci_init(host, SDIO0_BASE, sdio_clock_frequency());
    if (rc) {
        return rc;
    }

    rc = sd_card_init(card, host, SD_MAX_CLK_HZ);
    if (rc) {
        /* The controller is up even though no card answered. */
        sdhci_shutdown(host);
        return rc;
    }
    printf("Initialized %u MB SD card, %u Hz clock\n",
           (unsigned int)(card->blocks >> 11), (unsigned int)host->clk_hz);
    return 0;
}

/* Find the partition of an image through the partition table of the card. */
static int sd_find_image(const struct boot_image *image,
                         const struct block_dev *dev,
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
        printf("%s: no usable SD partition%s%s rc=%d\n", image->name,
               image->sd_partition ? " " : "",
               image->sd_partition ? image->sd_partition : "", rc);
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
    struct image_source src;
    struct block_dev dev = {
        .ctx = &sd_card,
        .block_size = SD_BLOCK_SIZE,
        .bounce = sd_bounce,
        .read = sd_block_read,
    };

    /* Shutting the controller down powers the card off, so start over. */
    rc = sd_init(&sdhci, &sd_card);
    if (rc) {
        printf("SD init failed rc=%d\n", rc);
        return rc;
    }
    dev.blocks = sd_card.blocks;

    rc = sd_find_image(image, &dev, &src);
    if (!rc) {
        rc = boot_image_load_image(image, &image_source_read, &src, entry);
        if (rc) {
            printf("failed to load boot_images from SD rc=%d\n", rc);
        }
    }

    /* shutdown the SD controller even if the load failed */
    shutdown_rc = sdhci_shutdown(&sdhci);
    return rc ? rc : shutdown_rc;
}

/* Bounds of the RCPU SRAM images can be loaded into: [start, end) */
extern char __avail_sram_start[] __attribute__((weak));
extern char __avail_sram_end[] __attribute__((weak));

int platform_atlantis_load_boot_image(const struct boot_image *image,
                                      uint32_t *entry)
{
    int rc;
    if (!image || !entry) {
        return -EINVAL;
    }

    switch (get_boot_mode()) {
    case SOC_RCPU_BOOT_MODE_SEL_NOR:
        rc = load_image_nor(image, entry);
        break;
    case SOC_RCPU_BOOT_MODE_SEL_SD:
        rc = load_image_sd(image, entry);
        break;
    default:
        /* UART boot is not supported in HILT yet */
        rc = -EINVAL;
        break;
    }

    if (*entry < (uintptr_t)__avail_sram_start ||
        *entry >= (uintptr_t)__avail_sram_end) {
        /* Zero out the entry if it is not from within available rcpu sram */
        *entry = 0;
    }

    return rc;
}
