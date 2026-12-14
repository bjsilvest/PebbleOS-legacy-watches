/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! Charger without a PMIC (original Pebble): USB power and charging status on
//! GPIOs, optional charge enable and fast charge outputs, and the battery
//! voltage through a divider on the ADC. After the stock battery_tintin
//! driver.

#include <errno.h>

#include <pbl/drivers/adc/stm32.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/power/charger/gpio_adc.h>
#include <pbl/kernel/work.h>
#include <pbl/util/misc.h>

#define USB_CONN_DEBOUNCE_MS 400

static const struct pbl_charger_gpio_adc *s_dev;
static bool s_debounced_usb_connected;

static bool prv_usb_connected_raw(void) {
  return pbl_gpio_get(&s_dev->vusb_stat) == 1;
}

static void prv_set_charge_enable(bool enable) {
  if (pbl_gpio_is_connected(&s_dev->chg_en)) {
    pbl_gpio_set(&s_dev->chg_en, enable);
  }
}

static void prv_debounce_callback(struct pbl_work *work) {
  const bool connected = prv_usb_connected_raw();

  if (connected == s_debounced_usb_connected) {
    return;
  }
  s_debounced_usb_connected = connected;
  if (!connected) {
    // Unplugged: leave the charger in a sane state for next time.
    prv_set_charge_enable(true);
  }
  pbl_charger_report_online_changed(&s_dev->charger);
}

static PBL_DELAYED_WORK_DEFINE(s_debounce_work, prv_debounce_callback);

static void prv_start_debounce(void *data) {
  pbl_delayed_work_reschedule(&pbl_sys_workq_high, &s_debounce_work,
                              PBL_MSEC(USB_CONN_DEBOUNCE_MS));
}

static void prv_vusb_interrupt_handler(void) {
  pbl_sys_work_call_from_isr(prv_start_debounce, nullptr);
}

static int prv_init(const struct pbl_charger *charger) {
  s_dev = PBL_CONTAINER_OF(charger, const struct pbl_charger_gpio_adc, charger);

  pbl_gpio_configure(&s_dev->vusb_stat, PBL_GPIO_INPUT);
  pbl_gpio_configure(&s_dev->chg_stat, PBL_GPIO_INPUT);
  if (pbl_gpio_is_connected(&s_dev->chg_fast)) {
    pbl_gpio_configure(&s_dev->chg_fast, PBL_GPIO_OUTPUT_INACTIVE);
  }
  if (pbl_gpio_is_connected(&s_dev->chg_en)) {
    pbl_gpio_configure(&s_dev->chg_en, PBL_GPIO_OUTPUT_ACTIVE);
  }

  const ExtiConfig exti = pbl_exti_stm32_config(&s_dev->vusb_stat);
  exti_configure_pin(exti, ExtiTrigger_RisingFalling, prv_vusb_interrupt_handler);
  exti_enable(exti);

  s_debounced_usb_connected = prv_usb_connected_raw();

  return 0;
}

static int prv_is_online(const struct pbl_charger *charger, bool *online) {
  *online = s_debounced_usb_connected;

  return 0;
}

static int prv_get_status(const struct pbl_charger *charger, enum pbl_charger_status *status) {
  // The status line only tells charging from not
  *status = (pbl_gpio_get(&s_dev->chg_stat) == 1) ? PBL_CHARGER_STATUS_CONSTANT_CURRENT
                                                  : PBL_CHARGER_STATUS_UNKNOWN;

  return 0;
}

static int prv_get_measurements(const struct pbl_charger *charger,
                                struct pbl_charger_measurements *meas) {
  uint32_t vref_total;
  uint32_t vmon_total;

  if (s_dev->vbat_scale_denominator == 0U) {
    return -EINVAL;
  }

  pbl_adc_stm32_read(s_dev->vbat_adc_channel, &s_dev->vbat_adc_pin, &vref_total, &vmon_total);
  meas->voltage_mv = (int32_t)pbl_adc_stm32_to_mv(
      vref_total, vmon_total, s_dev->vbat_scale_numerator, s_dev->vbat_scale_denominator);
  // No fuel gauge: current and temperature are not measured.
  meas->current_ua = 0;
  meas->temp_mc = 25000;

  return 0;
}

static int prv_enable(const struct pbl_charger *charger, bool enable) {
  prv_set_charge_enable(enable);

  return 0;
}

const struct pbl_charger_ops pbl_charger_gpio_adc_ops = {
  .init = prv_init,
  .is_online = prv_is_online,
  .get_status = prv_get_status,
  .get_measurements = prv_get_measurements,
  .enable = prv_enable,
};
