/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/flash/driver.h>
#include <pbl/util/units.h>

/**
 * @brief Micron N25Q032 or N25Q064 SPI NOR of the original Pebble (tintin), on the board's
 * BOARD_CONFIG_NOR_SPI bus.
 */
struct pbl_flash_n25q {
  /** Flash. */
  struct pbl_flash flash;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_flash_ops pbl_flash_n25q_ops;
/** @endcond */

#define PBL_FLASH_N25Q_DEFINE(sym, _name, _size)                                                \
  PBL_FLASH_STATE_DEFINE(sym);                                                                  \
  static const struct pbl_flash_geometry sym##_geometry = {                                     \
    .size = (_size),                                                                            \
    .page_size = 256U,                                                                          \
    .sector_size = PBL_KIB(64),                                                                 \
    .subsector_size = PBL_KIB(4),                                                               \
    .sector_erase_ms = 700U,                                                                    \
    .subsector_erase_ms = 250U,                                                                 \
  };                                                                                            \
  PBL_DEVICE_INSTANCE(sym, struct pbl_flash_n25q, struct pbl_flash, flash) {                    \
    .flash = PBL_FLASH_INIT(sym, _name, nullptr, &pbl_flash_n25q_ops, &sym##_geometry, nullptr, \
                            nullptr),                                                           \
  }
