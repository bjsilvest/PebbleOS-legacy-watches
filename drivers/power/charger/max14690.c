/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! Maxim MAX14690 PMIC on snowy and spalding. Register values are the stock firmware's.
//!
//! The battery is read through the PMIC's MON output, which divides the selected rail down into
//! the ADC's range.

#include <errno.h>

#include <pbl/board.h>
#include <pbl/drivers/adc/stm32.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/power/charger/max14690.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/sched.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DECLARE(driver_charger, CONFIG_DRIVER_CHARGER_LOG_LEVEL);

#define MAX14690_CHIP_ID 0x01

#define USB_CONN_DEBOUNCE_MS 1000

enum {
  REG_CHIP_ID = 0x00,
  REG_STATUSA = 0x02,
  REG_STATUSB = 0x03,
  REG_INTA = 0x05,
  REG_INTB = 0x06,
  REG_INT_MASK_A = 0x07,
  REG_CHG_CNTL_A = 0x0A,
  REG_CHG_CNTL_B = 0x0B,
  REG_CH_TMR = 0x0C,
  REG_LDO2_CONFIG = 0x14,
  REG_MON_CFG = 0x19,
  REG_PWR_CFG = 0x1F,
};

// LDO mode bits of a configuration register: 01 enabled, 00 disabled
#define LDO_MODE_MASK 0x06U
#define LDO_MODE_ON   0x02U

//! LDO ramp time, 2.6 ms
#define LDO_RAMP_MS 3U

//! A rail routed to the MON output: ratio is the divider (1-4), source the MON_CFG selection.
struct mon_config {
  uint8_t ratio;
  uint8_t source;
};

static const struct mon_config MON_VBAT = {3, 0b001};

//! Reported when the PMIC did not answer at init. A made-up low value would make the system try,
//! and fail, to power off through the absent PMIC.
#define BATTERY_NOMINAL_MV 3900

//! The interrupt handler has no context: one PMIC per board. Null if it did not answer at init.
static const struct pbl_charger_max14690 *s_pmic;

//! Held from selecting a MON source until it is deselected.
static PBL_MUTEX_DEFINE(s_mon_lock);

static const struct pbl_charger_max14690 *prv_pmic(const struct pbl_charger *charger) {
  return PBL_CONTAINER_OF(charger, const struct pbl_charger_max14690, charger);
}

static int prv_read(const struct pbl_charger_max14690 *pmic, uint8_t reg, uint8_t *val) {
  return pbl_i2c_reg_read_byte(&pmic->i2c, reg, val);
}

static int prv_write(const struct pbl_charger_max14690 *pmic, uint8_t reg, uint8_t val) {
  return pbl_i2c_reg_write_byte(&pmic->i2c, reg, val);
}

static int prv_set_charger(const struct pbl_charger_max14690 *pmic, bool enable) {
  return pbl_i2c_reg_update_byte(&pmic->i2c, REG_CHG_CNTL_A, 0x01U, enable ? 0x01U : 0U);
}

//! Stock charger settings.
static int prv_config_charger(const struct pbl_charger_max14690 *pmic) {
  const uint8_t CHARGE_VOLTAGE_4300 = 0b101;
  int ret;

  // The charger's state machine can report "complete" when plugged in with the battery between
  // VBATREG - VBATRECHG and VBATREG, which is likely given the battery's internal resistance.
  // Raise VBATREG to 4.35 V, cycle the charger, then set the real values so it recovers into
  // charging.
  (void)prv_write(pmic, REG_CHG_CNTL_A, 0xCD);
  (void)prv_set_charger(pmic, false);
  (void)prv_set_charger(pmic, true);

  const uint8_t chg_ctrl_a = 1 << 7 |                   // Auto-stop
                             1 << 6 |                   // Auto-restart
                             0 << 4 |                   // 70 mV recharge threshold
                             CHARGE_VOLTAGE_4300 << 1 | // 4.30 V charge complete
                             1 << 0;                    // Charger enabled
  ret = prv_write(pmic, REG_CHG_CNTL_A, chg_ctrl_a);
  if (ret != 0) {
    return ret;
  }

  const uint8_t chg_ctrl_b = 6 << 4 | // 3.00 V precharge threshold
                             1 << 2 | // 0.1C precharge current
                             1 << 0;  // 0.1C charge done current
  ret = prv_write(pmic, REG_CHG_CNTL_B, chg_ctrl_b);
  if (ret != 0) {
    return ret;
  }

  const uint8_t ch_tmr = 1 << 4 | // 15 min maintain charge timeout
                         2 << 2 | // 300 min fast charge timeout
                         0 << 0;  // 30 min precharge timeout
  return prv_write(pmic, REG_CH_TMR, ch_tmr);
}

static int prv_set_ldo(const struct pbl_charger_max14690 *pmic, uint8_t config_reg, bool enable) {
  return pbl_i2c_reg_update_byte(&pmic->i2c, config_reg, LDO_MODE_MASK, enable ? LDO_MODE_ON : 0U);
}

static void prv_clear_pending_interrupts(const struct pbl_charger_max14690 *pmic) {
  // Reading the interrupt registers clears them; an interrupt does not fire while its bit is
  // already set.
  uint8_t throwaway;

  (void)prv_read(pmic, REG_INTA, &throwaway);
  (void)prv_read(pmic, REG_INTB, &throwaway);
}

static int prv_is_online(const struct pbl_charger *charger, bool *online) {
  uint8_t val;
  int ret;

  ret = prv_read(prv_pmic(charger), REG_STATUSB, &val);
  if (ret != 0) {
    return ret;
  }

  *online = ((val >> 3) & 1U) != 0U;

  return 0;
}

static void prv_debounce_cb(struct pbl_work *work) {
  const struct pbl_charger_max14690 *pmic = s_pmic;
  bool online = false;
  uint8_t status_a = 0;
  uint8_t status_b = 0;

  // As the class does around the operations
  pbl_mutex_lock(&pmic->charger.state->lock, PBL_FOREVER);
  (void)prv_is_online(&pmic->charger, &online);
  if (online) {
    // Configure the charger whenever the cable is connected
    (void)prv_config_charger(pmic);
  }
  (void)prv_read(pmic, REG_STATUSA, &status_a);
  (void)prv_read(pmic, REG_STATUSB, &status_b);
  pbl_mutex_unlock(&pmic->charger.state->lock);

  PBL_LOG_INFO("PMIC plugged? %s StatusA 0x%x StatusB 0x%x", online ? "YES" : "NO", status_a,
               status_b);

  pbl_charger_report_online_changed(&pmic->charger);
}

static PBL_DELAYED_WORK_DEFINE(s_debounce_work, prv_debounce_cb);

static void prv_handle_interrupt(void *data) {
  prv_clear_pending_interrupts(s_pmic);
  pbl_delayed_work_reschedule(&pbl_sys_workq_high, &s_debounce_work,
                              PBL_MSEC(USB_CONN_DEBOUNCE_MS));
}

static void prv_interrupt_handler(void) {
  pbl_sys_work_call_from_isr(prv_handle_interrupt, nullptr);
}

static void prv_configure_interrupts(const struct pbl_charger_max14690 *pmic) {
  const ExtiConfig exti = pbl_exti_stm32_config(&pmic->int_gpio);

  exti_configure_pin(exti, ExtiTrigger_Falling, prv_interrupt_handler);
  exti_enable(exti);

  // UsbOk only
  (void)prv_write(pmic, REG_INT_MASK_A, 0x08);
  prv_clear_pending_interrupts(pmic);
}

static int prv_init(const struct pbl_charger *charger) {
  const struct pbl_charger_max14690 *pmic = prv_pmic(charger);
  uint8_t chip_id;
  int ret;

  ret = pbl_gpio_configure(&pmic->int_gpio, PBL_GPIO_INPUT | PBL_GPIO_PULL_UP);
  if (ret != 0) {
    return ret;
  }

  // The system uses the charger throughout and asserts that it is ready: without the PMIC, as
  // under emulation, come up with a nominal battery instead of failing.
  if (prv_read(pmic, REG_CHIP_ID, &chip_id) != 0) {
    PBL_LOG_ERR("MAX14690 not found; battery state unknown");
    return 0;
  }
  if (chip_id != MAX14690_CHIP_ID) {
    PBL_LOG_ERR("MAX14690 whoami 0x%x, expecting 0x%x", chip_id, MAX14690_CHIP_ID);
    return 0;
  }

  s_pmic = pmic;

  (void)prv_config_charger(pmic);
  prv_configure_interrupts(pmic);

  // LDO2 (3.2 V) powers the display FPGA
  ret = prv_set_ldo(pmic, REG_LDO2_CONFIG, true);
  if (ret != 0) {
    PBL_LOG_ERR("Could not enable LDO2 (%d)", ret);
  } else {
    pbl_sleep_ms(LDO_RAMP_MS);
  }

  return 0;
}

static int prv_get_status(const struct pbl_charger *charger, enum pbl_charger_status *status) {
  uint8_t val;
  int ret;

  ret = prv_read(prv_pmic(charger), REG_STATUSA, &val);
  if (ret != 0) {
    return ret;
  }

  switch (val & 0x07U) {
    case 0x02: // Pre-charge
      *status = PBL_CHARGER_STATUS_TRICKLE;
      break;
    case 0x03: // Fast charge, CC
      *status = PBL_CHARGER_STATUS_CONSTANT_CURRENT;
      break;
    case 0x04: // Fast charge, CV
    case 0x05: // Maintain charge
      *status = PBL_CHARGER_STATUS_CONSTANT_VOLTAGE;
      break;
    case 0x06: // Maintain charge done
      *status = PBL_CHARGER_STATUS_FULL;
      break;
    default:
      *status = PBL_CHARGER_STATUS_UNKNOWN;
      break;
  }

  return 0;
}

static uint32_t prv_read_mon_mv(const struct pbl_charger_max14690 *pmic,
                                const struct mon_config *config) {
  uint32_t vref_total;
  uint32_t vmon_total;

  pbl_mutex_lock(&s_mon_lock, PBL_FOREVER);
  // 4:1 is 0b00, 1:1 is 0b11
  (void)prv_write(pmic, REG_MON_CFG, ((4U - config->ratio) << 4) | config->source);
  // Let the reading settle: the line has some capacitance
  pbl_busy_wait_us(200);
  pbl_adc_stm32_read(pmic->mon_adc_channel, &pmic->mon_adc_pin, &vref_total, &vmon_total);
  (void)prv_write(pmic, REG_MON_CFG, 0);
  pbl_mutex_unlock(&s_mon_lock);

  return pbl_adc_stm32_to_mv(vref_total, vmon_total, config->ratio, 1);
}

static int prv_get_measurements(const struct pbl_charger *charger,
                                struct pbl_charger_measurements *meas) {
  // No current or temperature measurement
  meas->voltage_mv = (s_pmic != nullptr) ? (int32_t)prv_read_mon_mv(prv_pmic(charger), &MON_VBAT)
                                         : BATTERY_NOMINAL_MV;
  meas->current_ua = 0;
  meas->temp_mc = 25000;

  return 0;
}

static int prv_enable(const struct pbl_charger *charger, bool enable) {
  return prv_set_charger(prv_pmic(charger), enable);
}

const struct pbl_charger_ops pbl_charger_max14690_ops = {
  .init = prv_init,
  .is_online = prv_is_online,
  .get_status = prv_get_status,
  .get_measurements = prv_get_measurements,
  .enable = prv_enable,
};

// Standby keeps the backup domain (RTC) powered; a button press wakes the watch.
static void prv_sys_power_off(enum pbl_sys_off_mode mode, void *user_data) {
  const struct pbl_charger_max14690 *pmic = s_pmic;
  int ret;

  // I2C transfers need the scheduler
  if (pmic == nullptr || pbl_in_isr() || pbl_irq_is_locked() || !pbl_kernel_is_running()) {
    return;
  }

  ret = prv_write(pmic, REG_PWR_CFG, 0xB2);
  if (ret == 0) {
    // The PMIC removes our power any time now
    while (1) {
    }
  }

  PBL_LOG_ERR("Could not power off (%d), resetting", ret);
}

PBL_SYS_OFF_HANDLER_DEFINE(max14690_power_off, PBL_SYS_OFF_POWER_OFF, PBL_SYS_OFF_PRIO_DEFAULT,
                           prv_sys_power_off, nullptr);

static const struct pbl_regulator_max14690 *prv_ldo(const struct pbl_regulator *reg) {
  return PBL_CONTAINER_OF(reg, const struct pbl_regulator_max14690, reg);
}

static int prv_ldo_enable(const struct pbl_regulator *reg) {
  const struct pbl_regulator_max14690 *ldo = prv_ldo(reg);

  return prv_set_ldo(ldo->pmic, ldo->config_reg, true);
}

static int prv_ldo_disable(const struct pbl_regulator *reg) {
  const struct pbl_regulator_max14690 *ldo = prv_ldo(reg);

  return prv_set_ldo(ldo->pmic, ldo->config_reg, false);
}

const struct pbl_regulator_ops pbl_regulator_max14690_ops = {
  .enable = prv_ldo_enable,
  .disable = prv_ldo_disable,
};
