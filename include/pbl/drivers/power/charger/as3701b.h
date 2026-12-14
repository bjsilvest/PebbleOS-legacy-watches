/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/power/charger/driver.h>

/**
 * @defgroup drivers_charger_as3701b AS3701B
 * @ingroup drivers_charger
 * @brief ams AS3701B PMIC: @ref drivers_charger_driver "charger", rails, display VCOM clock, and
 * the battery voltage measurement through an STM32 ADC channel.
 * @{
 */

/** @brief AS3701B charger. */
struct pbl_charger_as3701b {
  /** Charger. */
  struct pbl_charger charger;
  /** I2C device. */
  struct pbl_i2c_dev i2c;
  /** Interrupt pin (active low). */
  struct pbl_gpio int_gpio;
  /** ADC channel the battery divider is on. */
  uint8_t vbat_adc_channel;
  /** ADC input pin of the battery divider. */
  struct pbl_gpio vbat_adc_pin;
  /** Battery divider ratio: Vbat = Vpin * numerator / denominator. */
  uint32_t vbat_scale_numerator;
  /** Battery divider ratio denominator. */
  uint32_t vbat_scale_denominator;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_charger_ops pbl_charger_as3701b_ops;
/** @endcond */

/**
 * @brief Define an AS3701B.
 *
 * @param sym Symbol of the charger, a struct pbl_charger.
 * @param _bus I2C bus.
 * @param _addr 7-bit I2C address.
 * @param ... Designated initializers of the struct pbl_charger_as3701b fields.
 */
#define PBL_CHARGER_AS3701B_DEFINE(sym, _bus, _addr, ...)                                \
  PBL_CHARGER_STATE_DEFINE(sym);                                                         \
  PBL_DEVICE_INSTANCE(sym, struct pbl_charger_as3701b, struct pbl_charger, charger) {    \
    .charger = PBL_CHARGER_INIT(sym, "as3701b", &(_bus)->dev, &pbl_charger_as3701b_ops), \
    .i2c = PBL_I2C_DEV(_bus, _addr), __VA_ARGS__                                         \
  }

/**
 * @brief Get the supply voltage the PMIC regulates the system rail to while external power is
 * in, which cannot be measured.
 *
 * @param[out] mv Voltage in mV.
 * @return 0, @c -ENODEV if the PMIC is not up, or a negative errno.
 */
int pbl_charger_as3701b_get_vsup_mv(uint16_t *mv);

/** @} */
