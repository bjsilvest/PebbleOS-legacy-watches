/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! ams AS3701B PMIC on silk. Register values are the stock firmware's.

#include <errno.h>

#include <pbl/board.h>
#include <pbl/drivers/adc/stm32.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/power/charger/as3701b.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/sched.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/bits.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

PBL_LOG_MODULE_DECLARE(driver_charger, CONFIG_DRIVER_CHARGER_LOG_LEVEL);

#define CHARGER_DEBOUNCE_MS 400

#define AS3701B_CHIP_ID 0x11

enum {
  REG_SD1_VOLTAGE = 0x01,
  REG_GPIO2_CNTL = 0x0a,
  REG_GPIO5_CNTL = 0x0d,
  REG_GPIO_SIG_OUT = 0x20,
  REG_REFERENCE_CNTL = 0x35,
  REG_RESET_CNTL = 0x36,
  REG_REG_STANDBY_MOD1 = 0x39,
  REG_PWM_CNTL_L = 0x41,
  REG_PWM_CNTL_H = 0x42,
  REG_INT_MASK_1 = 0x74,
  REG_INT_MASK_2 = 0x75,
  REG_INT_STATUS_1 = 0x77,
  REG_INT_STATUS_2 = 0x78,
  REG_CHARGE_CNTL = 0x80,
  REG_CHARGE_VOLTAGE_CNTL = 0x81,
  REG_CHARGE_CURRENT_CNTL = 0x82,
  REG_CHARGE_CONFIG_1 = 0x83,
  REG_CHARGE_CONFIG_2 = 0x84,
  REG_CHARGE_STATUS_1 = 0x86,
  REG_CHARGE_STATUS_2 = 0x87,
  REG_CHIP_ID = 0x90,
};

// InterruptStatus1 and InterruptMask1
#define INT1_EOC    PBL_BIT(3) // End of charge
#define INT1_CHDET  PBL_BIT(4) // Charger detected
#define INT1_LOWBAT PBL_BIT(7) // BSUP dropped below ResVoltFall

// PMIC GPIO driving the battery divider enable
#define PMIC_GPIO5 PBL_BIT(4)

//! Reported when the PMIC did not answer at init. A made-up low value would make the system try,
//! and fail, to power off through the absent PMIC.
#define BATTERY_NOMINAL_MV 3900

//! The interrupt handler has no context: one PMIC per board. Null if it did not answer at init.
static const struct pbl_charger_as3701b *s_pmic;

//! GPIO output states, so single outputs change without a read-modify-write.
static uint8_t s_gpio_output_state;

static const struct pbl_charger_as3701b *prv_pmic(const struct pbl_charger *charger) {
  return PBL_CONTAINER_OF(charger, const struct pbl_charger_as3701b, charger);
}

static int prv_read(const struct pbl_charger_as3701b *pmic, uint8_t reg, uint8_t *val) {
  return pbl_i2c_reg_read_byte(&pmic->i2c, reg, val);
}

static int prv_write(const struct pbl_charger_as3701b *pmic, uint8_t reg, uint8_t val) {
  return pbl_i2c_reg_write_byte(&pmic->i2c, reg, val);
}

static int prv_set_bit(const struct pbl_charger_as3701b *pmic, uint8_t reg, uint8_t bit,
                       bool enable) {
  return pbl_i2c_reg_update_byte(&pmic->i2c, reg, PBL_BIT(bit), enable ? PBL_BIT(bit) : 0U);
}

static int prv_set_gpio_outputs(const struct pbl_charger_as3701b *pmic, uint8_t set_mask,
                                uint8_t clear_mask) {
  uint8_t state = (s_gpio_output_state | set_mask) & ~clear_mask;
  int ret;

  ret = prv_write(pmic, REG_GPIO_SIG_OUT, state);
  if (ret == 0) {
    s_gpio_output_state = state;
  }

  return ret;
}

//! Reading the interrupt status registers clears them.
static void prv_clear_pending_interrupts(const struct pbl_charger_as3701b *pmic) {
  uint8_t throwaway;

  (void)prv_read(pmic, REG_INT_STATUS_1, &throwaway);
  (void)prv_read(pmic, REG_INT_STATUS_2, &throwaway);
}

static int prv_is_online(const struct pbl_charger *charger, bool *online);
static int prv_get_status(const struct pbl_charger *charger, enum pbl_charger_status *status);

static void prv_debounce_cb(struct pbl_work *work) {
  enum pbl_charger_status status = PBL_CHARGER_STATUS_UNKNOWN;
  bool online = false;

  (void)prv_get_status(&s_pmic->charger, &status);
  (void)prv_is_online(&s_pmic->charger, &online);
  PBL_LOG_INFO("AS3701b Interrupt: Charging? %s Plugged? %s",
               (status != PBL_CHARGER_STATUS_UNKNOWN) ? "YES" : "NO", online ? "YES" : "NO");

  pbl_charger_report_online_changed(&s_pmic->charger);
}

static PBL_DELAYED_WORK_DEFINE(s_debounce_work, prv_debounce_cb);

static void prv_handle_interrupt(void *data) {
  prv_clear_pending_interrupts(s_pmic);
  pbl_delayed_work_reschedule(&pbl_sys_workq_high, &s_debounce_work, PBL_MSEC(CHARGER_DEBOUNCE_MS));
}

static void prv_interrupt_handler(void) {
  pbl_sys_work_call_from_isr(prv_handle_interrupt, nullptr);
}

static void prv_configure_interrupts(const struct pbl_charger_as3701b *pmic) {
  const ExtiConfig exti = pbl_exti_stm32_config(&pmic->int_gpio);

  // Clear pending interrupts in case we were woken from standby
  prv_clear_pending_interrupts(pmic);

  exti_configure_pin(exti, ExtiTrigger_Falling, prv_interrupt_handler);
  exti_enable(exti);

  (void)prv_write(pmic, REG_INT_MASK_1, (uint8_t)~(INT1_LOWBAT | INT1_CHDET | INT1_EOC));
  (void)prv_write(pmic, REG_INT_MASK_2, 0xff);
}

//! 160 Hz clock on PMIC GPIO2, the display VCOM: divisor 16 and 195 us high/low,
//! 1000000 / (16 * 195 * 2) = ~160 Hz.
static int prv_start_160hz_clock(const struct pbl_charger_as3701b *pmic) {
  const uint8_t pwm_high_low_time_us = (195 - 1);
  uint8_t ref_cntl;
  int ret;

  (void)prv_write(pmic, REG_PWM_CNTL_H, pwm_high_low_time_us);
  (void)prv_write(pmic, REG_PWM_CNTL_L, pwm_high_low_time_us);

  ret = prv_read(pmic, REG_REFERENCE_CNTL, &ref_cntl);
  if (ret != 0) {
    return ret;
  }

  // Divisor of 16
  ret = prv_write(pmic, REG_REFERENCE_CNTL, ref_cntl | 0x3);
  if (ret != 0) {
    return ret;
  }

  // GPIO2: mode output (bits 6-4 = 1), iosf PWM (bits 3-0 = 0xe)
  return prv_write(pmic, REG_GPIO2_CNTL, (1 << 4) | 0x0e);
}

static int prv_set_charger(const struct pbl_charger_as3701b *pmic, bool enable) {
  // ChargerControl bit 5: enable charging from USB
  return prv_set_bit(pmic, REG_CHARGE_CNTL, 5, enable);
}

static void prv_configure_charging(const struct pbl_charger_as3701b *pmic) {
  // Low current range, constant current 118 mA
  int ret = prv_set_bit(pmic, REG_CHARGE_CNTL, 7, true);

  if (ret == 0) {
    ret = pbl_i2c_reg_update_byte(&pmic->i2c, REG_CHARGE_CURRENT_CNTL, 0x0f, 0x09);
  }
  if (ret != 0) {
    PBL_LOG_ERR("Could not set the charge current (%d)", ret);
  }

  // EOC current: 5% of constant current
  (void)prv_set_bit(pmic, REG_CHARGE_CONFIG_2, 5, false);
  // EOC 4.30V (3.82V + 0.02V * 0x18), Vsup_min kept at 4.20V
  (void)prv_write(pmic, REG_CHARGE_VOLTAGE_CNTL, 0x18 | (1 << 6));
  (void)prv_set_charger(pmic, true);
  // AutoResume: resume charging on a voltage drop after EOC
  (void)prv_set_bit(pmic, REG_CHARGE_CNTL, 6, true);
}

static void prv_configure_battery_measure(const struct pbl_charger_as3701b *pmic) {
  // PMIC GPIO5 (battery measure enable): open-drain, no pull, inverted. 1 drives it low
  // (measure), 0 lets it float.
  if (prv_write(pmic, REG_GPIO5_CNTL, 0b10100000) != 0 ||
      prv_set_gpio_outputs(pmic, 0, PMIC_GPIO5) != 0) {
    PBL_LOG_ERR("Could not configure the battery measure control GPIO");
  }
}

//! The STM32F4 may hit a power down reset at 1.76V and the rail has a 3% tolerance, so raise it
//! to 1.825V for a 1.77V minimum.
static void prv_set_sd1_voltage(const struct pbl_charger_as3701b *pmic) {
  // V_SD1 = 1.4V + (0x51 - 0x40) * 25mV = 1.825V
  (void)pbl_i2c_reg_update_byte(&pmic->i2c, REG_SD1_VOLTAGE, 0x3f, 0x51 & 0x3f);
}

static void prv_log_reset_reason(const struct pbl_charger_as3701b *pmic) {
  uint8_t reset_cntl;

  if (prv_read(pmic, REG_RESET_CNTL, &reset_cntl) != 0) {
    PBL_LOG_ERR("Failed to read the RESET_CNTL register");
    return;
  }

  if ((reset_cntl >> 4) != 0U) {
    PBL_LOG_INFO("PMIC reset reason mask: 0x%x", reset_cntl >> 4);
  }
}

static int prv_init(const struct pbl_charger *charger) {
  const struct pbl_charger_as3701b *pmic = prv_pmic(charger);
  uint8_t chip_id;
  int ret;

  ret = pbl_gpio_configure(&pmic->int_gpio, PBL_GPIO_INPUT | PBL_GPIO_PULL_UP);
  if (ret != 0) {
    return ret;
  }

  // The system uses the charger throughout and asserts that it is ready: without the PMIC, as
  // under emulation, come up with a nominal battery instead of failing.
  if (prv_read(pmic, REG_CHIP_ID, &chip_id) != 0) {
    PBL_LOG_ERR("AS3701B not found; battery state unknown");
    return 0;
  }
  if (chip_id != AS3701B_CHIP_ID) {
    PBL_LOG_ERR("AS3701B whoami 0x%x, expecting 0x%x", chip_id, AS3701B_CHIP_ID);
    return 0;
  }

  s_pmic = pmic;

  prv_log_reset_reason(pmic);

  // Sync the GPIO output register with what we think it holds
  if (prv_set_gpio_outputs(pmic, 0, 0) != 0) {
    PBL_LOG_ERR("Could not initialize PMIC GPIO outputs");
  }

  prv_set_sd1_voltage(pmic);
  ret = prv_start_160hz_clock(pmic);
  if (ret != 0) {
    PBL_LOG_ERR("Failed to start PMIC 160Hz PWM (%d)", ret);
    return ret;
  }
  prv_configure_battery_measure(pmic);
  prv_configure_interrupts(pmic);
  prv_configure_charging(pmic);

  // Override the OTP 'onkey_lpress_reset': shut down rather than reset on a long button hold
  (void)prv_set_bit(pmic, REG_REFERENCE_CNTL, 5, false);

  return 0;
}

static int prv_is_online(const struct pbl_charger *charger, bool *online) {
  uint8_t status;
  int ret;

  ret = prv_read(prv_pmic(charger), REG_CHARGE_STATUS_2, &status);
  if (ret != 0) {
    return ret;
  }

  // ChargerStatus2 bit 2: charger detected
  *online = (status & PBL_BIT(2)) != 0U;

  return 0;
}

static int prv_get_status(const struct pbl_charger *charger, enum pbl_charger_status *status) {
  uint8_t chg_status;
  int ret;

  ret = prv_read(prv_pmic(charger), REG_CHARGE_STATUS_1, &chg_status);
  if (ret != 0) {
    return ret;
  }

  // ChargerStatus1 bits 0-3: CC, maintain/resume, trickle, CV
  if ((chg_status & PBL_BIT(0)) != 0U) {
    *status = PBL_CHARGER_STATUS_CONSTANT_CURRENT;
  } else if ((chg_status & PBL_BIT(3)) != 0U) {
    *status = PBL_CHARGER_STATUS_CONSTANT_VOLTAGE;
  } else if ((chg_status & PBL_BIT(2)) != 0U) {
    *status = PBL_CHARGER_STATUS_TRICKLE;
  } else if ((chg_status & PBL_BIT(1)) != 0U) {
    // Maintain: still charging, as the stock firmware reported it
    *status = PBL_CHARGER_STATUS_CONSTANT_VOLTAGE;
  } else {
    *status = PBL_CHARGER_STATUS_UNKNOWN;
  }

  return 0;
}

static int prv_get_measurements(const struct pbl_charger *charger,
                                struct pbl_charger_measurements *meas) {
  const struct pbl_charger_as3701b *pmic = prv_pmic(charger);
  uint32_t vref_total;
  uint32_t vmon_total;

  // No current or temperature measurement
  meas->current_ua = 0;
  meas->temp_mc = 25000;

  if (s_pmic == nullptr) {
    meas->voltage_mv = BATTERY_NOMINAL_MV;
    return 0;
  }

  // PMIC GPIO5 driven low enables the battery divider
  if (prv_set_gpio_outputs(pmic, PMIC_GPIO5, 0) != 0) {
    PBL_LOG_WRN("Failed to enable battery measure. Battery voltage reading will be bogus.");
  }
  pbl_adc_stm32_read(pmic->vbat_adc_channel, &pmic->vbat_adc_pin, &vref_total, &vmon_total);
  (void)prv_set_gpio_outputs(pmic, 0, PMIC_GPIO5);

  meas->voltage_mv = (int32_t)pbl_adc_stm32_to_mv(
      vref_total, vmon_total, pmic->vbat_scale_numerator, pmic->vbat_scale_denominator);

  return 0;
}

static int prv_enable(const struct pbl_charger *charger, bool enable) {
  return prv_set_charger(prv_pmic(charger), enable);
}

const struct pbl_charger_ops pbl_charger_as3701b_ops = {
  .init = prv_init,
  .is_online = prv_is_online,
  .get_status = prv_get_status,
  .get_measurements = prv_get_measurements,
  .enable = prv_enable,
};

int pbl_charger_as3701b_get_vsup_mv(uint16_t *mv) {
  static const uint16_t vsup_mv[] = {4400, 4500, 4600, 4700, 4800, 4900, 5000, 5500};
  uint8_t cfg;
  int ret;

  if (s_pmic == nullptr) {
    return -ENODEV;
  }

  ret = prv_read(s_pmic, REG_CHARGE_CONFIG_1, &cfg);
  if (ret != 0) {
    return ret;
  }

  *mv = vsup_mv[(cfg & 0x6) >> 1];

  return 0;
}

//! A full power off would cut every rail and lose the RTC; enter standby instead, keeping LDO2
//! (the backup domain) on. A button press or a charger wakes the watch.
static void prv_sys_power_off(enum pbl_sys_off_mode mode, void *user_data) {
  const struct pbl_charger_as3701b *pmic = s_pmic;
  int ret;

  // I2C transfers need the scheduler
  if (pmic == nullptr || pbl_in_isr() || pbl_irq_is_locked() || !pbl_kernel_is_running()) {
    return;
  }

  // Only wake on charger detect
  (void)prv_write(pmic, REG_INT_MASK_1, (uint8_t)~INT1_CHDET);
  (void)prv_write(pmic, REG_INT_MASK_2, 0xff);
  prv_clear_pending_interrupts(pmic);

  // Reg_Standby_mod1: SD1 and LDO1 off, LDO2 on, regulator pulldowns off
  (void)prv_write(pmic, REG_REG_STANDBY_MOD1, 0xa);

  // standby_mode_on (ReferenceControl bit 4)
  ret = prv_set_bit(pmic, REG_REFERENCE_CNTL, 4, true);
  if (ret == 0) {
    while (1) {
    }
  }

  PBL_LOG_ERR("Could not power off (%d), resetting", ret);
}

PBL_SYS_OFF_HANDLER_DEFINE(as3701b_power_off, PBL_SYS_OFF_POWER_OFF, PBL_SYS_OFF_PRIO_DEFAULT,
                           prv_sys_power_off, nullptr);
