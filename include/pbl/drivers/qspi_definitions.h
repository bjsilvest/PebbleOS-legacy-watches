/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/kernel/sem.h>



/**
 * @defgroup drivers_qspi_definitions QSPI port
 * @ingroup drivers
 * @brief Board description of a QSPI port.
 *
 * The fields depend on the SoC.
 * @{
 */

/** @brief Number of QSPI data lines. */
#define QSPI_NUM_DATA_PINS (4)

/** @brief QSPI port state, owned by the driver. */
typedef struct QSPIPortState {
  /** Serializes transfers. */
  struct pbl_sem sem;
  /** Port initialized. */
  bool initialized;
} QSPIPortState;

/** @brief QSPI port board description. */
typedef const struct QSPIPort {
  /** Driver state. */
  QSPIPortState *state;
  /** Maximum clock frequency in Hz. */
  uint32_t clock_speed_hz;
  /** Cycles between status reads when auto-polling. */
  uint16_t auto_polling_interval;
  /** Chip select pin and its alternate function. */
  struct pbl_gpio cs_gpio;
  uint8_t cs_af;
  /** Clock pin and its alternate function. */
  struct pbl_gpio clk_gpio;
  uint8_t clk_af;
  /** Data pins, IO0 to IO3, and their alternate function. */
  struct pbl_gpio data_gpio[QSPI_NUM_DATA_PINS];
  uint8_t data_af;
  /** Flash size in bytes, a power of two. */
  uint32_t flash_size;
} QSPIPort;

/** @} */
