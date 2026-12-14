/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/flash/driver.h>
#include <pbl/util/units.h>

/**
 * @brief Spansion S29VS parallel NOR on the STM32F439 FMC, mapped at 0x60000000 (snowy).
 *
 * The four 32 KiB bottom boot sectors are the flash's subsectors; everywhere else only whole
 * 128 KiB sectors erase.
 */
struct pbl_flash_s29vs {
  /** Flash. */
  struct pbl_flash flash;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_flash_ops pbl_flash_s29vs_ops;
/** @endcond */

/** @brief Keep the FMC and its pins powered, e.g. while flash contents are read in place. */
void pbl_flash_s29vs_use(void);

/** @brief Drop @p num uses taken with pbl_flash_s29vs_use(). */
void pbl_flash_s29vs_release_many(uint32_t num);

#define PBL_FLASH_S29VS_DEFINE(sym, _name)                                                       \
  PBL_FLASH_STATE_DEFINE(sym);                                                                   \
  static const struct pbl_flash_geometry sym##_geometry = {                                      \
    .size = PBL_MIB(16),                                                                         \
    .page_size = 64U,                                                                            \
    .sector_size = PBL_KIB(128),                                                                 \
    .subsector_size = PBL_KIB(32),                                                               \
    .sector_erase_ms = 800U,                                                                     \
    .subsector_erase_ms = 800U,                                                                  \
  };                                                                                             \
  PBL_DEVICE_INSTANCE(sym, struct pbl_flash_s29vs, struct pbl_flash, flash) {                    \
    .flash = PBL_FLASH_INIT(sym, _name, nullptr, &pbl_flash_s29vs_ops, &sym##_geometry, nullptr, \
                            nullptr),                                                            \
  }
