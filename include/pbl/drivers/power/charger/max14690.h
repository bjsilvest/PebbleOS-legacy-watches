/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/power/charger/driver.h>
#include <pbl/drivers/regulator/driver.h>

/**
 * @defgroup drivers_charger_max14690 MAX14690
 * @ingroup drivers_charger
 * @brief Maxim MAX14690 PMIC: @ref drivers_charger_driver "charger" and battery measurement
 * through its MON output, its LDOs as @ref drivers_regulator_driver "regulators".
 * @{
 */

/** @brief MAX14690 charger. */
struct pbl_charger_max14690 {
  /** Charger. */
  struct pbl_charger charger;
  /** I2C device. */
  struct pbl_i2c_dev i2c;
  /** Interrupt pin (active low). */
  struct pbl_gpio int_gpio;
  /** ADC channel of the MON output. */
  uint8_t mon_adc_channel;
  /** ADC input pin of the MON output. */
  struct pbl_gpio mon_adc_pin;
};

/** @brief MAX14690 LDO. */
struct pbl_regulator_max14690 {
  /** Regulator. */
  struct pbl_regulator reg;
  /** PMIC. */
  const struct pbl_charger_max14690 *pmic;
  /** Configuration register of the LDO. */
  uint8_t config_reg;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_charger_ops pbl_charger_max14690_ops;
extern const struct pbl_regulator_ops pbl_regulator_max14690_ops;
/** @endcond */

/** @brief Configuration register of LDO3. */
#define PBL_MAX14690_LDO3 0x16U

/**
 * @brief Define a MAX14690.
 *
 * @param sym Symbol of the charger, a struct pbl_charger.
 * @param _bus I2C bus.
 * @param _addr 7-bit I2C address.
 * @param ... Designated initializers of the struct pbl_charger_max14690 fields.
 */
#define PBL_CHARGER_MAX14690_DEFINE(sym, _bus, _addr, ...)                                 \
  PBL_CHARGER_STATE_DEFINE(sym);                                                           \
  PBL_DEVICE_INSTANCE(sym, struct pbl_charger_max14690, struct pbl_charger, charger) {     \
    .charger = PBL_CHARGER_INIT(sym, "max14690", &(_bus)->dev, &pbl_charger_max14690_ops), \
    .i2c = PBL_I2C_DEV(_bus, _addr), __VA_ARGS__                                           \
  }

/**
 * @brief Define an LDO of a MAX14690, switched off until used.
 *
 * @param sym Symbol of the regulator, a struct pbl_regulator.
 * @param _name Name.
 * @param _pmic PMIC, as defined by PBL_CHARGER_MAX14690_DEFINE().
 * @param _config_reg Configuration register of the LDO, such as #PBL_MAX14690_LDO3.
 */
#define PBL_REGULATOR_MAX14690_DEFINE(sym, _name, _pmic, _config_reg)                  \
  PBL_REGULATOR_STATE_DEFINE(sym);                                                     \
  PBL_DEVICE_INSTANCE(sym, struct pbl_regulator_max14690, struct pbl_regulator, reg) { \
    .reg = PBL_REGULATOR_INIT(sym, _name, &(_pmic##_inst).charger.dev,                 \
                              &pbl_regulator_max14690_ops, 2600, false),               \
    .pmic = &(_pmic##_inst), .config_reg = (_config_reg),                              \
  }

/** @} */
