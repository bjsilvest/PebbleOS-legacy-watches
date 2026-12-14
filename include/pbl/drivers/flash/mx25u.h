/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/flash/driver.h>
#include <pbl/drivers/flash/qspi_flash_definitions.h>
#include <pbl/util/units.h>

/** @brief Macronix MX25U64 on the STM32F412 QUADSPI (silk). */
struct pbl_flash_mx25u {
  /** Flash. */
  struct pbl_flash flash;
  /** QSPI flash on its port. */
  QSPIFlash *qspi_flash;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_flash_ops pbl_flash_mx25u_ops;
/** @endcond */

#define PBL_FLASH_MX25U_DEFINE(sym, _name, _qspi_flash)                                          \
  PBL_FLASH_STATE_DEFINE(sym);                                                                   \
  static const struct pbl_flash_geometry sym##_geometry = {                                      \
    .size = PBL_MIB(8),                                                                          \
    .page_size = 256U,                                                                           \
    .sector_size = PBL_KIB(64),                                                                  \
    .subsector_size = PBL_KIB(4),                                                                \
    .sector_erase_ms = 400U,                                                                     \
    .subsector_erase_ms = 40U,                                                                   \
  };                                                                                             \
  PBL_DEVICE_INSTANCE(sym, struct pbl_flash_mx25u, struct pbl_flash, flash) {                    \
    .flash = PBL_FLASH_INIT(sym, _name, nullptr, &pbl_flash_mx25u_ops, &sym##_geometry, nullptr, \
                            nullptr),                                                            \
    .qspi_flash = (_qspi_flash),                                                                 \
  }
