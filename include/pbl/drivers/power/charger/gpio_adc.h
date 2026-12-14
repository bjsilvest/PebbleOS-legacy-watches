/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/power/charger/driver.h>

/**
 * @defgroup drivers_charger_gpio_adc GPIO and ADC charger
 * @ingroup drivers_charger
 * @brief Charger without a PMIC (the original Pebble): USB power and charging status on GPIOs,
 * an optional charge enable and fast charge (kept off) output, and the battery voltage through
 * a divider on the ADC.
 *
 * Only one instance is supported.
 * @{
 */

/** @brief GPIO and ADC charger. */
struct pbl_charger_gpio_adc {
  /** Charger. */
  struct pbl_charger charger;
  /** USB power present, on an EXTI line. */
  struct pbl_gpio vusb_stat;
  /** The charger is charging. */
  struct pbl_gpio chg_stat;
  /** Optional fast charge output, kept inactive. */
  struct pbl_gpio chg_fast;
  /** Optional charge enable output. */
  struct pbl_gpio chg_en;
  /** ADC channel of the battery divider. */
  uint8_t vbat_adc_channel;
  /** ADC input pin of the battery divider. */
  struct pbl_gpio vbat_adc_pin;
  /** Battery voltage over the ADC voltage, as a fraction. */
  uint32_t vbat_scale_numerator;
  uint32_t vbat_scale_denominator;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_charger_ops pbl_charger_gpio_adc_ops;
/** @endcond */

/**
 * @brief Define a GPIO and ADC charger.
 *
 * @param sym Symbol of the instance, a struct pbl_charger.
 * @param ... Designated initializers of the remaining fields.
 */
#define PBL_CHARGER_GPIO_ADC_DEFINE(sym, ...)                                                    \
  PBL_CHARGER_STATE_DEFINE(sym);                                                                 \
  PBL_DEVICE_INSTANCE(sym, struct pbl_charger_gpio_adc, struct pbl_charger, charger) {           \
    .charger = PBL_CHARGER_INIT(sym, "charger", nullptr, &pbl_charger_gpio_adc_ops), __VA_ARGS__ \
  }

/** @} */
