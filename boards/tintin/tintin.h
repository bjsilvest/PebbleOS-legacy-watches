/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

// Original Pebble (tintin): Kickstarter ev2_4, retail v1_5, the Pebble Steel
// (v2_0) and the bb2 bigboard QEMU emulates. Pins from the stock
// board_ev2_4.c/.h, board_v1_5.c/.h, board_v2_0.c/.h and board_bb2.c/.h.
// ev2_4 has the USB power and Bluetooth wake lines swapped and no charger
// controls; bb2 has the vibe on another pin; v1_5 and v2_0 have the debug UART
// on other pins; v2_0 has its backlight on an I2C LED controller.

#include "../board_stm32.h"

#define BT_VENDOR_ID   0x0154
#define BT_VENDOR_NAME "Pebble Technology"

// Pressed buttons pull their line to the common line (PA0), which the board
// drives low; the lines have external pull-ups.
static const struct pbl_gpio BOARD_BUTTON_COM = PBL_GPIO(STM32_GPIOA, 0, 0);

static const BoardConfigSharpDisplay BOARD_CONFIG_DISPLAY = {
  .spi = SPI2,
  .spi_rcc = RCC_APB1Periph_SPI2,
  .spi_af = GPIO_AF_SPI2,
  .clk = PBL_GPIO(STM32_GPIOB, 13, 0),
  .mosi = PBL_GPIO(STM32_GPIOB, 15, 0),
  .cs = PBL_GPIO(STM32_GPIOB, 12, 0),
  .on_ctrl = PBL_GPIO(STM32_GPIOB, 14, PBL_GPIO_OPEN_DRAIN),
  .power_5v = PBL_GPIO(STM32_GPIOC, 5, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_OPEN_DRAIN),
  .extcomin = PBL_GPIO(STM32_GPIOB, 1, 0),
  .rotated_180 = true,
};

// N25Q032 on SPI1
static const BoardConfigNorSpi BOARD_CONFIG_NOR_SPI = {
  .spi = SPI1,
  .spi_rcc = RCC_APB2Periph_SPI1,
  .spi_af = GPIO_AF_SPI1,
  .sclk = PBL_GPIO(STM32_GPIOA, 5, 0),
  .miso = PBL_GPIO(STM32_GPIOA, 6, 0),
  .mosi = PBL_GPIO(STM32_GPIOA, 7, 0),
  .scs = PBL_GPIO(STM32_GPIOA, 4, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
};

// MCO1 on PA8 outputs the LSE, the CC2564's 32 kHz slow clock.
static const struct pbl_gpio BOARD_MCO1 = PBL_GPIO(STM32_GPIOA, 8, 0);

#ifdef CONFIG_NIMBLE_HCI_UART_STM32
// CC2564A HCI: USART1 with hardware flow control.
extern UARTDevice *const BT_HCI_USART;
#define BOARD_BT_HCI_USART USART1

// nSHUTDOWN: active (low) keeps the controller off.
static const struct pbl_gpio BOARD_BT_SHUTDOWN = PBL_GPIO(STM32_GPIOA, 3, PBL_GPIO_ACTIVE_LOW);
// The controller's RTS, our CTS: active (low) when it can take bytes.
static const struct pbl_gpio BOARD_BT_CTS = PBL_GPIO(STM32_GPIOA, 11, PBL_GPIO_ACTIVE_LOW);
// Our RTS, normally driven by the UART; held high while the controller sleeps.
static const struct pbl_gpio BOARD_BT_HOST_RTS = PBL_GPIO(STM32_GPIOA, 12, 0);
#endif
