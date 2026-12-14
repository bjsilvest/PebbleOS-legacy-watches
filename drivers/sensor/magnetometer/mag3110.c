/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! NXP MAG3110 magnetometer on I2C (snowy, tintin), as the stock firmware
//! drove it: raw mode with automatic sensor reset, 5 or 20 Hz, an interrupt
//! per sample. An optional switched supply is on only while sampling.

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <pbl/board.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/regulator.h>
#include <pbl/drivers/sensor/magnetometer/mag3110.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

PBL_LOG_MODULE_DEFINE(driver_mag_mag3110, CONFIG_DRIVER_SENSOR_MAG_LOG_LEVEL);

#define DR_STATUS_REG 0x00
#define OUT_X_MSB_REG 0x01 // a 6-byte read here returns X, Y, Z
#define WHO_AM_I_REG  0x07
#define SYSMOD_REG    0x08
#define CTRL_REG1     0x10
#define CTRL_REG2     0x11

#define MAG3110_WHOAMI 0xc4

// Data rate bits of CTRL_REG1 (datasheet table 25), oversampling 0
#define CTRL_REG1_ODR_20HZ (0x1 << 6)
#define CTRL_REG1_ODR_5HZ  (0x2 << 6)
#define CTRL_REG1_ACTIVE   0x01
// Automatic magnetic sensor reset, raw mode
#define CTRL_REG2_AUTO_RESET_RAW 0xA0

// One unit is 0.1 uT
#define MAG3110_CHAN(mod, offset) \
  PBL_SENSOR_CHAN(PBL_SENSOR_MAGN, mod, offset, PBL_SENSOR_FMT_S16_BE, 100, 1, -9, 0)

const struct pbl_sensor_chan pbl_mag3110_chans[3] = {
  MAG3110_CHAN(PBL_SENSOR_MOD_X, 0),
  MAG3110_CHAN(PBL_SENSOR_MOD_Y, 2),
  MAG3110_CHAN(PBL_SENSOR_MOD_Z, 4),
};

// The single instance, for interrupt and work contexts
static const struct pbl_mag3110 *s_dev;
//! Sampling rate, 0 in standby.
static uint8_t s_rate_hz;
//! Frames are reported.
static bool s_report;
//! Time of the last data ready interrupt, in microseconds of uptime.
static uint64_t s_int_time_us;

static int prv_read(uint8_t reg, uint8_t len, uint8_t *data) {
  return pbl_i2c_burst_read(&s_dev->i2c, reg, data, len);
}

static int prv_write(uint8_t reg, uint8_t data) {
  return pbl_i2c_reg_write_byte(&s_dev->i2c, reg, data);
}

static ExtiConfig prv_exti(void) {
  return pbl_exti_stm32_config(&s_dev->int_gpio);
}

//! Switch the optional supply, on only while sampling.
static void prv_supply(bool on) {
  if (s_dev->supply == nullptr) {
    return;
  }

  if (on) {
    (void)pbl_regulator_enable(s_dev->supply);
    // Supply up and the chip out of its 1.7 ms power-on reset
    pbl_sleep_ms(10);
  } else {
    (void)pbl_regulator_disable(s_dev->supply);
  }
}

//! Standby: not sampling and no interrupts. Takes up to 1/ODR (200 ms at
//! 5 Hz) to take effect. A sample finished meanwhile is read out: its data
//! ready interrupt would otherwise stay high, and the rising edge EXTI would
//! miss every sample after it.
static int prv_enter_standby_mode(void) {
  int ret;

  ret = prv_write(CTRL_REG1, 0x00);
  if (ret != 0) {
    return ret;
  }

  for (int i = 0; i < 150; ++i) {
    uint8_t sysmod = 0;
    ret = prv_read(SYSMOD_REG, 1, &sysmod);
    if (ret != 0) {
      return ret;
    }
    if (sysmod == 0) {
      uint8_t raw_data[7];
      return prv_read(DR_STATUS_REG, sizeof(raw_data), raw_data);
    }
    pbl_sleep_ms(2);
  }

  return -ETIMEDOUT;
}

//! Read a frame; reading clears the data ready interrupt.
static int prv_read_sample(uint8_t frame[MAG3110_FRAME_SIZE]) {
  uint8_t raw_data[7];
  int ret;

  // DR_STATUS_REG is right before the data registers.
  ret = prv_read(DR_STATUS_REG, sizeof(raw_data), raw_data);
  if (ret != 0) {
    return ret;
  }

  memcpy(frame, &raw_data[1], MAG3110_FRAME_SIZE);

  return 0;
}

static void prv_sample_work_cb(void *data) {
  uint8_t frame[MAG3110_FRAME_SIZE];

  pbl_sensor_lock(&s_dev->sensor);

  // Spurious: fired after sampling was turned off.
  if (s_rate_hz == 0U || prv_read_sample(frame) != 0 || !s_report) {
    goto out;
  }

  uint8_t *buf = pbl_sensor_buf_alloc(&s_dev->sensor, nullptr);
  if (buf == nullptr) {
    goto out;
  }

  memcpy(buf, frame, MAG3110_FRAME_SIZE);

  const struct pbl_sensor_batch batch = {
    .data = buf,
    .chans = pbl_mag3110_chans,
    .num_chans = PBL_ARRAY_SIZE(pbl_mag3110_chans),
    .stride = MAG3110_FRAME_SIZE,
    .num_frames = 1U,
    .timestamp_us = s_int_time_us,
    .interval_us = 1000000U / s_rate_hz,
  };

  pbl_sensor_report(&s_dev->sensor, &batch);

out:
  pbl_sensor_unlock(&s_dev->sensor);
}

static void prv_interrupt_handler(void) {
  s_int_time_us = pbl_uptime_us();
  pbl_sys_work_call_high_from_isr(prv_sample_work_cb, nullptr);
}

static int prv_init(const struct pbl_sensor *sensor) {
  uint8_t whoami = 0;

  s_dev = PBL_CONTAINER_OF(sensor, const struct pbl_mag3110, sensor);

  prv_supply(true);
  const int ret = prv_read(WHO_AM_I_REG, 1, &whoami);
  prv_supply(false);
  if (ret != 0 || whoami != MAG3110_WHOAMI) {
    PBL_LOG_WRN("MAG3110 whoami 0x%x, expecting 0x%x", whoami, MAG3110_WHOAMI);
    return -ENODEV;
  }

  (void)pbl_gpio_configure(&s_dev->int_gpio, PBL_GPIO_INPUT);
  exti_configure_pin(prv_exti(), ExtiTrigger_Rising, prv_interrupt_handler);

  return 0;
}

//! Move the chip from s_rate_hz to @p rate_hz.
static int prv_apply_rate(uint8_t rate_hz) {
  // The rate can only change in standby.
  int ret = prv_enter_standby_mode();
  if (ret != 0) {
    return ret;
  }

  if (rate_hz == 0U) {
    exti_disable(prv_exti());
    return 0;
  }

  if (s_rate_hz == 0U) {
    ret = prv_write(CTRL_REG2, CTRL_REG2_AUTO_RESET_RAW);
    if (ret != 0) {
      return ret;
    }
    exti_enable(prv_exti());
  }

  return prv_write(CTRL_REG1,
                   ((rate_hz == 20U) ? CTRL_REG1_ODR_20HZ : CTRL_REG1_ODR_5HZ) | CTRL_REG1_ACTIVE);
}

static int prv_set_rate(int32_t *mhz) {
  uint8_t rate_hz = 0U;

  if (*mhz < 0) {
    return -EINVAL;
  }

  if (*mhz > 0) {
    rate_hz = (*mhz > 5000) ? 20U : 5U;
  }

  if (rate_hz != s_rate_hz) {
    PBL_LOG_DBG("Setting sample rate to %u Hz", rate_hz);

    if (s_rate_hz == 0U) {
      prv_supply(true);
    }
    const int ret = prv_apply_rate(rate_hz);
    if (ret != 0) {
      if (s_rate_hz == 0U) {
        // Starting failed: back to stopped
        exti_disable(prv_exti());
        prv_supply(false);
      }
      return ret;
    }
    if (rate_hz == 0U) {
      prv_supply(false);
    }

    s_rate_hz = rate_hz;
  }

  *mhz = (int32_t)s_rate_hz * 1000;

  return 0;
}

static int prv_attr_set(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                        enum pbl_sensor_attr attr, int32_t *val) {
  switch (attr) {
    case PBL_SENSOR_ATTR_SAMPLING_FREQUENCY:
      return prv_set_rate(val);
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      // No FIFO: every frame, or none
      s_report = *val >= 0;
      *val = s_report ? 0 : PBL_SENSOR_LATENCY_NONE;
      return 0;
    default:
      return -ENOTSUP;
  }
}

static int prv_attr_get(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                        enum pbl_sensor_attr attr, int32_t *val) {
  switch (attr) {
    case PBL_SENSOR_ATTR_SAMPLING_FREQUENCY:
      *val = (int32_t)s_rate_hz * 1000;
      return 0;
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      *val = s_report ? 0 : PBL_SENSOR_LATENCY_NONE;
      return 0;
    case PBL_SENSOR_ATTR_BATCH_MAX:
      *val = 1;
      return 0;
    default:
      return -ENOTSUP;
  }
}

static const int32_t s_rates_mhz[] = {5000, 20000};

static int prv_attr_get_avail(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                              enum pbl_sensor_attr attr, struct pbl_sensor_attr_avail *avail) {
  if (attr != PBL_SENSOR_ATTR_SAMPLING_FREQUENCY) {
    return -ENOTSUP;
  }

  *avail = (struct pbl_sensor_attr_avail){
    .kind = PBL_SENSOR_AVAIL_LIST,
    .num = PBL_ARRAY_SIZE(s_rates_mhz),
    .vals = s_rates_mhz,
  };

  return 0;
}

static int prv_sensor_read(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                           struct pbl_sensor_frame *frame) {
  int ret;

  if (s_rate_hz == 0U) {
    return -ENODATA;
  }

  ret = prv_read_sample(frame->data);
  if (ret != 0) {
    return ret;
  }

  frame->chans = pbl_mag3110_chans;
  frame->num_chans = PBL_ARRAY_SIZE(pbl_mag3110_chans);
  frame->timestamp_us = pbl_uptime_us();

  return 0;
}

const struct pbl_sensor_ops pbl_mag3110_ops = {
  .init = prv_init,
  .read = prv_sensor_read,
  .attr_set = prv_attr_set,
  .attr_get = prv_attr_get,
  .attr_get_avail = prv_attr_get_avail,
};
