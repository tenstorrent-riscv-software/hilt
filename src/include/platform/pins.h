/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Pin definitions for Atlantis SoC. Pins are grouped into banks of 32. Each pin
 * has a primary function and auxiliary function. The pins are named after their
 * primary.
 *
 */

#ifndef __PLATFORM_PINS_H__
#define __PLATFORM_PINS_H__

#define PIN_BANKS     7
#define PINS_PER_BANK 32


static inline unsigned int pin_bank(unsigned int pin)
{
    return pin / PINS_PER_BANK;
}

static inline unsigned int pin_bit(unsigned int pin)
{
    return pin % PINS_PER_BANK;
}

#define PIN(bank, bit) ((bank) * PINS_PER_BANK + (bit))

/* Bank 0 */
#define PIN_I2C3_SCL         PIN(0, 0)
#define PIN_I2C2_SDA         PIN(0, 1)
#define PIN_I2C2_SCL         PIN(0, 2)
#define PIN_I2C1_SDA         PIN(0, 3)
#define PIN_I2C1_SCL         PIN(0, 4)
#define PIN_I2C0_SDA         PIN(0, 5)
#define PIN_I2C0_SCL         PIN(0, 6)
#define PIN_I2C0_SMBSUS      PIN(0, 7)
#define PIN_I2C0_SMBALERT    PIN(0, 8)
#define PIN_SPI3_SCLK        PIN(0, 9)
#define PIN_SPI3_MOSI        PIN(0, 10)
#define PIN_SPI3_CSN         PIN(0, 11)
#define PIN_SPI3_MISO        PIN(0, 12)
#define PIN_SPI2_SCLK        PIN(0, 13)
#define PIN_SPI2_MOSI        PIN(0, 14)
#define PIN_SPI2_CSN         PIN(0, 15)
#define PIN_SPI2_MISO        PIN(0, 16)
#define PIN_SPI1_SCLK        PIN(0, 17)
#define PIN_SPI1_MOSI        PIN(0, 18)
#define PIN_SPI1_CSN         PIN(0, 19)
#define PIN_SPI1_MISO        PIN(0, 20)
#define PIN_SPI0_SCLK        PIN(0, 21)
#define PIN_SPI0_MOSI        PIN(0, 22)
#define PIN_SPI0_CSN         PIN(0, 23)
#define PIN_SPI0_MISO        PIN(0, 24)
#define PIN_JTAG_TRSTN       PIN(0, 25)
#define PIN_JTAG_TDO         PIN(0, 26)
#define PIN_JTAG_TDI         PIN(0, 27)
#define PIN_JTAG_TMS         PIN(0, 28)
#define PIN_JTAG_TCK         PIN(0, 29)
#define PIN_PWR2_EN          PIN(0, 30)
#define PIN_PWR1_EN          PIN(0, 31)

/* Bank 1, bits 25 and 26 are reserved */
#define PIN_GPIO_DATA16      PIN(1, 0)
#define PIN_GPIO_DATA15      PIN(1, 1)
#define PIN_GPIO_DATA14      PIN(1, 2)
#define PIN_GPIO_DATA13      PIN(1, 3)
#define PIN_GPIO_DATA12      PIN(1, 4)
#define PIN_GPIO_DATA11      PIN(1, 5)
#define PIN_GPIO_DATA10      PIN(1, 6)
#define PIN_GPIO_DATA9       PIN(1, 7)
#define PIN_GPIO_DATA8       PIN(1, 8)
#define PIN_GPIO_DATA7       PIN(1, 9)
#define PIN_GPIO_DATA6       PIN(1, 10)
#define PIN_GPIO_DATA5       PIN(1, 11)
#define PIN_GPIO_DATA4       PIN(1, 12)
#define PIN_GPIO_DATA3       PIN(1, 13)
#define PIN_GPIO_DATA2       PIN(1, 14)
#define PIN_GPIO_DATA1       PIN(1, 15)
#define PIN_GPIO_DATA0       PIN(1, 16)
#define PIN_UART4_TXD        PIN(1, 17)
#define PIN_UART4_RXD        PIN(1, 18)
#define PIN_UART3_TXD        PIN(1, 19)
#define PIN_UART3_RXD        PIN(1, 20)
#define PIN_UART2_TXD        PIN(1, 21)
#define PIN_UART2_RXD        PIN(1, 22)
#define PIN_UART1_TXD        PIN(1, 23) /* alt: MM_DE */
#define PIN_UART1_RXD        PIN(1, 24) /* alt: MM_VSYNC */
#define PIN_UART0_TXD        PIN(1, 27) /* alt: MM_HSYNC */
#define PIN_UART0_RXD        PIN(1, 28) /* alt: MM_PCLK */
#define PIN_I2C4_SDA         PIN(1, 29)
#define PIN_I2C4_SCL         PIN(1, 30)
#define PIN_I2C3_SDA         PIN(1, 31)

/* Bank 2 */
#define PIN_TMR4_TRIG        PIN(2, 0) /* alt: MM_R[4] */
#define PIN_TMR3_TRIG        PIN(2, 1) /* alt: MM_R[3] */
#define PIN_TMR2_TRIG        PIN(2, 2) /* alt: MM_R[2] */
#define PIN_TMR1_TRIG        PIN(2, 3) /* alt: MM_R[1] */
#define PIN_TMR0_TRIG        PIN(2, 4) /* alt: MM_R[0] */
#define PIN_CAN1_STBY        PIN(2, 5)
#define PIN_CAN1_RXD         PIN(2, 6)
#define PIN_CAN1_TXD         PIN(2, 7)
#define PIN_CAN0_STBY        PIN(2, 8)
#define PIN_CAN0_RXD         PIN(2, 9)
#define PIN_CAN0_TXD         PIN(2, 10)
#define PIN_QSPI_CSN         PIN(2, 11)
#define PIN_QSPI_DATA3       PIN(2, 12)
#define PIN_QSPI_DATA2       PIN(2, 13)
#define PIN_QSPI_DATA1       PIN(2, 14)
#define PIN_QSPI_DATA0       PIN(2, 15)
#define PIN_QSPI_SCLK        PIN(2, 16)
#define PIN_GPIO_DATA31      PIN(2, 17)
#define PIN_GPIO_DATA30      PIN(2, 18)
#define PIN_GPIO_DATA29      PIN(2, 19)
#define PIN_GPIO_DATA28      PIN(2, 20)
#define PIN_GPIO_DATA27      PIN(2, 21)
#define PIN_GPIO_DATA26      PIN(2, 22)
#define PIN_GPIO_DATA25      PIN(2, 23)
#define PIN_GPIO_DATA24      PIN(2, 24)
#define PIN_GPIO_DATA23      PIN(2, 25)
#define PIN_GPIO_DATA22      PIN(2, 26)
#define PIN_GPIO_DATA21      PIN(2, 27)
#define PIN_GPIO_DATA20      PIN(2, 28)
#define PIN_GPIO_DATA19      PIN(2, 29)
#define PIN_GPIO_DATA18      PIN(2, 30)
#define PIN_GPIO_DATA17      PIN(2, 31)

/* Bank 3 */
#define PIN_HDMI_SCL         PIN(3, 0)
#define PIN_I2S1_SCLK        PIN(3, 1)
#define PIN_I2S1_WS          PIN(3, 2)
#define PIN_I2S1_SDO3        PIN(3, 3)
#define PIN_I2S1_SDO2        PIN(3, 4)
#define PIN_I2S1_SDO1        PIN(3, 5)
#define PIN_I2S1_SDO0        PIN(3, 6)
#define PIN_I2S1_SDI3        PIN(3, 7)
#define PIN_I2S1_SDI2        PIN(3, 8)
#define PIN_I2S1_SDI1        PIN(3, 9)
#define PIN_I2S1_SDI0        PIN(3, 10)
#define PIN_I2S0_SCLK        PIN(3, 11)
#define PIN_I2S0_WS          PIN(3, 12)
#define PIN_I2S0_SDO3        PIN(3, 13)
#define PIN_I2S0_SDO2        PIN(3, 14)
#define PIN_I2S0_SDO1        PIN(3, 15)
#define PIN_I2S0_SDO0        PIN(3, 16)
#define PIN_I2S0_SDI3        PIN(3, 17)
#define PIN_I2S0_SDI2        PIN(3, 18)
#define PIN_I2S0_SDI1        PIN(3, 19)
#define PIN_I2S0_SDI0        PIN(3, 20)
#define PIN_TMR7_PWM         PIN(3, 21) /* alt: MM_B[4] */
#define PIN_TMR6_PWM         PIN(3, 22) /* alt: MM_B[3] */
#define PIN_TMR5_PWM         PIN(3, 23) /* alt: MM_B[2] */
#define PIN_TMR4_PWM         PIN(3, 24) /* alt: MM_B[1] */
#define PIN_TMR3_PWM         PIN(3, 25) /* alt: MM_B[0] */
#define PIN_TMR2_PWM         PIN(3, 26) /* alt: MM_G[5] */
#define PIN_TMR1_PWM         PIN(3, 27) /* alt: MM_G[4] */
#define PIN_TMR0_PWM         PIN(3, 28) /* alt: MM_G[3] */
#define PIN_TMR7_TRIG        PIN(3, 29) /* alt: MM_G[2] */
#define PIN_TMR6_TRIG        PIN(3, 30) /* alt: MM_G[1] */
#define PIN_TMR5_TRIG        PIN(3, 31) /* alt: MM_G[0] */

/* Bank 4 */
#define PIN_GMAC0_RXD3       PIN(4, 0)
#define PIN_GMAC0_RXD2       PIN(4, 1)
#define PIN_GMAC0_RXD1       PIN(4, 2)
#define PIN_GMAC0_RXD0       PIN(4, 3)
#define PIN_GMAC0_RXER       PIN(4, 4)
#define PIN_GMAC0_RXDV       PIN(4, 5)
#define PIN_GMAC0_TXD7       PIN(4, 6)
#define PIN_GMAC0_TXD6       PIN(4, 7)
#define PIN_GMAC0_TXD5       PIN(4, 8)
#define PIN_GMAC0_TXD4       PIN(4, 9)
#define PIN_GMAC0_TXD3       PIN(4, 10)
#define PIN_GMAC0_TXD2       PIN(4, 11)
#define PIN_GMAC0_TXD1       PIN(4, 12)
#define PIN_GMAC0_TXD0       PIN(4, 13)
#define PIN_GMAC0_TXER       PIN(4, 14)
#define PIN_GMAC0_TXEN       PIN(4, 15)
#define PIN_GMAC0_MDO        PIN(4, 16)
#define PIN_GMAC0_MDC        PIN(4, 17)
#define PIN_GMAC0_TXCLK      PIN(4, 18)
#define PIN_GMAC0_RXCLK      PIN(4, 19)
#define PIN_GMAC0_REFCLK     PIN(4, 20)
#define PIN_GMAC0_COL        PIN(4, 21)
#define PIN_ASC_JTGTDO       PIN(4, 22)
#define PIN_ASC_JTGTDI       PIN(4, 23)
#define PIN_ASC_JTGTMS       PIN(4, 24)
#define PIN_ASC_JTGTCK       PIN(4, 25)
#define PIN_ASC_JTGTRSTN     PIN(4, 26)
#define PIN_BOOT_MODE2       PIN(4, 27)
#define PIN_BOOT_MODE1       PIN(4, 28)
#define PIN_BOOT_MODE0       PIN(4, 29)
#define PIN_TJ_MAX           PIN(4, 30)
#define PIN_HDMI_SDA         PIN(4, 31)

/* Bank 5 */
#define PIN_GMAC1_CRS        PIN(5, 0)
#define PIN_GMAC1_RXD7       PIN(5, 1)
#define PIN_GMAC1_RXD6       PIN(5, 2)
#define PIN_GMAC1_RXD5       PIN(5, 3)
#define PIN_GMAC1_RXD4       PIN(5, 4)
#define PIN_GMAC1_RXD3       PIN(5, 5)
#define PIN_GMAC1_RXD2       PIN(5, 6)
#define PIN_GMAC1_RXD1       PIN(5, 7)
#define PIN_GMAC1_RXD0       PIN(5, 8)
#define PIN_GMAC1_RXER       PIN(5, 9)
#define PIN_GMAC1_RXDV       PIN(5, 10)
#define PIN_GMAC1_TXD7       PIN(5, 11)
#define PIN_GMAC1_TXD6       PIN(5, 12)
#define PIN_GMAC1_TXD5       PIN(5, 13)
#define PIN_GMAC1_TXD4       PIN(5, 14)
#define PIN_GMAC1_TXD3       PIN(5, 15)
#define PIN_GMAC1_TXD2       PIN(5, 16)
#define PIN_GMAC1_TXD1       PIN(5, 17)
#define PIN_GMAC1_TXD0       PIN(5, 18)
#define PIN_GMAC1_TXER       PIN(5, 19)
#define PIN_GMAC1_TXEN       PIN(5, 20)
#define PIN_GMAC1_MDO        PIN(5, 21)
#define PIN_GMAC1_MDC        PIN(5, 22)
#define PIN_GMAC1_TXCLK      PIN(5, 23)
#define PIN_GMAC1_RXCLK      PIN(5, 24)
#define PIN_GMAC1_REFCLK     PIN(5, 25)
#define PIN_GMAC1_COL        PIN(5, 26)
#define PIN_GMAC0_CRS        PIN(5, 27)
#define PIN_GMAC0_RXD7       PIN(5, 28)
#define PIN_GMAC0_RXD6       PIN(5, 29)
#define PIN_GMAC0_RXD5       PIN(5, 30)
#define PIN_GMAC0_RXD4       PIN(5, 31)

/* Bank 6, bits 0 to 29 are reserved */
#define PIN_GMAC1_INTR       PIN(6, 30)
#define PIN_GMAC0_INTR       PIN(6, 31)

#endif /* __PLATFORM_PINS_H__ */
