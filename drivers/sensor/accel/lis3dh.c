/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! ST LIS3DH accelerometer on I2C (the original Pebble), configured as the
//! stock firmware did: +/-4 g, high resolution, the FIFO watermark on INT1
//! and single clicks on any axis, the stock "shake", on INT2.
//!
//! Batches of more than one frame come from the FIFO in stream mode; a
//! batch of one uses the data ready interrupt. With neither data nor shake
//! detection wanted, the chip is powered down.

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <pbl/drivers/exti.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/sensor/accel/lis3dh.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

PBL_LOG_MODULE_DEFINE(driver_accel_lis3dh, CONFIG_DRIVER_SENSOR_ACCEL_LOG_LEVEL);

#define REG_WHO_AM_I    0x0fU
#define REG_CTRL1       0x20U
#define REG_CTRL3       0x22U
#define REG_CTRL4       0x23U
#define REG_CTRL5       0x24U
#define REG_CTRL6       0x25U
#define REG_OUT_X_L     0x28U
#define REG_FIFO_CTRL   0x2eU
#define REG_FIFO_SRC    0x2fU
#define REG_CLICK_CFG   0x38U
#define REG_CLICK_SRC   0x39U
#define REG_CLICK_THS   0x3aU
#define REG_TIME_LIMIT  0x3bU
#define REG_TIME_LATENC 0x3cU
#define REG_TIME_WINDOW 0x3dU

//! Set in the register address to read several registers in one go.
#define AUTO_INCREMENT 0x80U

#define WHO_AM_I_VAL 0x33U

#define CTRL1_XYZ_EN   0x07U
#define CTRL3_I1_DRDY  (1U << 4)
#define CTRL3_I1_WTM   (1U << 2)
#define CTRL4_BDU      (1U << 7)
#define CTRL4_FS_4G    (1U << 4)
#define CTRL4_HR       (1U << 3)
#define CTRL5_FIFO_EN  (1U << 6)
#define CTRL6_I2_CLICK (1U << 7)

#define FIFO_MODE_BYPASS 0x00U
#define FIFO_MODE_STREAM 0x80U
#define FIFO_SRC_OVRN    (1U << 6)
#define FIFO_SRC_FSS     0x1fU

#define CLICK_CFG_SINGLE_XYZ 0x15U
#define CLICK_SRC_IA         (1U << 6)
#define CLICK_SRC_SIGN       (1U << 3)
//! Latch the click interrupt until CLICK_SRC is read.
#define CLICK_THS_LIR (1U << 7)
#define CLICK_THS_MAX 0x7fU

//! The range the part runs at
#define LIS3DH_RANGE_MG 4000

// Raw words (12 bits, left aligned) to um/s2 at the range, 1 mg being 9806.65 um/s2
#define LIS3DH_UMS2_NUM (LIS3DH_RANGE_MG / 1000 * 9806650)
#define LIS3DH_UMS2_DEN 32768

#define LIS3DH_CHAN(mod, offset)                                                         \
  PBL_SENSOR_CHAN(PBL_SENSOR_ACCEL, mod, offset, PBL_SENSOR_FMT_S16_LE, LIS3DH_UMS2_NUM, \
                  LIS3DH_UMS2_DEN, -6, 0)

const struct pbl_sensor_chan pbl_lis3dh_chans[3] = {
  LIS3DH_CHAN(PBL_SENSOR_MOD_X, 0),
  LIS3DH_CHAN(PBL_SENSOR_MOD_Y, 2),
  LIS3DH_CHAN(PBL_SENSOR_MOD_Z, 4),
};

// Click threshold steps are the range over 128, in mg: steps to mm/s2, 1 mg being
// 196133 / 20000 mm/s2
#define CLICK_STEP_NUM ((int64_t)LIS3DH_RANGE_MG * 196133)
#define CLICK_STEP_DEN ((int64_t)128 * 20000)

//! Shake (click) detection on its own runs at 25 Hz, as stock did.
#define SHAKE_ODR_HZ 25U

static const struct {
  uint32_t hz;
  uint8_t odr;
} s_rates[] = {
  {1U, 0x1U}, {10U, 0x2U}, {25U, 0x3U}, {50U, 0x4U}, {100U, 0x5U}, {200U, 0x6U},
};

// Sampling frequencies in millihertz, ascending
static const int32_t s_freqs_mhz[] = {1000, 10000, 25000, 50000, 100000, 200000};

// The single instance, for interrupt and work contexts
static const struct pbl_lis3dh *s_dev;

static bool s_present;
//! Data sampling on, at s_data_hz.
static bool s_sampling;
static uint32_t s_data_hz = 25U;
//! Frames batched before a report: 0 none, 1 each one on data ready, more through the FIFO.
static uint16_t s_num_frames;
//! Report latency asked for, in microseconds, or PBL_SENSOR_LATENCY_NONE.
static int32_t s_latency_us = PBL_SENSOR_LATENCY_NONE;
static bool s_shake_enabled;
static uint8_t s_shake_threshold;
static volatile bool s_data_work_pending;
static volatile bool s_shake_work_pending;
//! A FIFO drain stopped for lack of a buffer.
static bool s_drain_pending;
//! Sampling interval measured from the time of the frames.
static struct pbl_sensor_rate s_rate;
//! Time of the last interrupt of each line, in microseconds of uptime.
static uint64_t s_int1_time_us;
static uint64_t s_int2_time_us;
//! The newest frame reported from the FIFO, and when.
static uint8_t s_last_frame[LIS3DH_FRAME_SIZE];
static uint64_t s_last_us;

static void prv_work_cb(void *data) {
  void (*work)(void) = data;

  pbl_sensor_lock(&s_dev->sensor);
  work();
  pbl_sensor_unlock(&s_dev->sensor);
}

//! Run driver work on the high priority system work queue, with the device lock held
static void prv_queue_work_from_isr(void (*work)(void)) {
  pbl_sys_work_call_high_from_isr(prv_work_cb, (void *)work);
}

static bool prv_write(uint8_t reg, uint8_t value) {
  return pbl_i2c_reg_write_byte(&s_dev->i2c, reg, value) == 0;
}

static bool prv_read(uint8_t reg, uint8_t *data, uint32_t len) {
  if (len > 1U) {
    reg |= AUTO_INCREMENT;
  }
  return pbl_i2c_burst_read(&s_dev->i2c, reg, data, len) == 0;
}

static ExtiConfig prv_exti(const struct pbl_gpio *gpio) {
  return pbl_exti_stm32_config(gpio);
}

static int32_t prv_click_threshold_mm_s2(uint8_t reg) {
  return (int32_t)((reg * CLICK_STEP_NUM + CLICK_STEP_DEN / 2) / CLICK_STEP_DEN);
}

static uint8_t prv_click_threshold_reg(int32_t mm_s2) {
  const int64_t reg =
      ((int64_t)PBL_MAX(mm_s2, 0) * CLICK_STEP_DEN + CLICK_STEP_NUM / 2) / CLICK_STEP_NUM;

  return (uint8_t)PBL_CLAMP(reg, 1, (int64_t)CLICK_THS_MAX);
}

//! Output data rate: the data rate when sampling, else the shake detection rate, else powered
//! down.
static uint32_t prv_active_hz(void) {
  if (s_sampling) {
    return s_data_hz;
  }
  return s_shake_enabled ? SHAKE_ODR_HZ : 0U;
}

static uint8_t prv_odr_bits(uint32_t hz) {
  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_rates); i++) {
    if (s_rates[i].hz == hz) {
      return s_rates[i].odr;
    }
  }
  return 0U;
}

//! The stock click timing: limit, latency and window in output samples.
static void prv_configure_click_timing(uint32_t hz) {
  prv_write(REG_TIME_LIMIT, PBL_MIN(hz * 2240U / 1000U, 0x7fU));
  prv_write(REG_TIME_LATENC, PBL_MIN(hz * 1280U / 1000U, 0xffU));
  prv_write(REG_TIME_WINDOW, PBL_MIN(hz * 5120U / 1000U, 0xffU));
}

//! Apply the whole configuration. Interrupts are off meanwhile.
static void prv_configure(void) {
  if (!s_present) {
    return;
  }
  exti_disable(prv_exti(&s_dev->int1));
  exti_disable(prv_exti(&s_dev->int2));

  const uint32_t hz = prv_active_hz();
  const uint16_t frames = s_sampling ? s_num_frames : 0U;
  const bool fifo = frames > 1U;

  // Power down while reconfiguring, which also empties the FIFO.
  prv_write(REG_CTRL1, 0x00U);
  prv_write(REG_FIFO_CTRL, FIFO_MODE_BYPASS);
  prv_write(REG_CTRL5, fifo ? CTRL5_FIFO_EN : 0x00U);
  prv_write(REG_CTRL3, fifo ? CTRL3_I1_WTM : ((frames == 1U) ? CTRL3_I1_DRDY : 0x00U));
  prv_write(REG_CTRL6, s_shake_enabled ? CTRL6_I2_CLICK : 0x00U);
  prv_write(REG_CLICK_CFG, s_shake_enabled ? CLICK_CFG_SINGLE_XYZ : 0x00U);
  prv_write(REG_CLICK_THS, CLICK_THS_LIR | s_shake_threshold);
  if (hz != 0U) {
    prv_configure_click_timing(hz);
  }
  if (fifo) {
    // The watermark interrupt fires once more than wtm frames are queued.
    prv_write(REG_FIFO_CTRL, FIFO_MODE_STREAM | (uint8_t)(frames - 1U));
  }
  if (hz == 0U) {
    return;
  }
  prv_write(REG_CTRL1, (uint8_t)(prv_odr_bits(hz) << 4) | CTRL1_XYZ_EN);
  pbl_sensor_rate_reset(&s_rate, 1000000U / hz);

  // Clear anything latched, then listen.
  uint8_t scratch[LIS3DH_FRAME_SIZE];
  prv_read(REG_CLICK_SRC, scratch, 1U);
  prv_read(REG_OUT_X_L, scratch, sizeof(scratch));
  if (frames > 0U) {
    exti_enable(prv_exti(&s_dev->int1));
  }
  if (s_shake_enabled) {
    exti_enable(prv_exti(&s_dev->int2));
  }
}

static void prv_report(uint8_t *buf, uint16_t num_frames, uint64_t timestamp_us) {
  const struct pbl_sensor_batch batch = {
    .data = buf,
    .chans = pbl_lis3dh_chans,
    .num_chans = PBL_ARRAY_SIZE(pbl_lis3dh_chans),
    .stride = LIS3DH_FRAME_SIZE,
    .num_frames = num_frames,
    .timestamp_us = timestamp_us,
    .interval_us = s_rate.interval_us,
  };

  memcpy(s_last_frame, &buf[(num_frames - 1U) * LIS3DH_FRAME_SIZE], LIS3DH_FRAME_SIZE);
  s_last_us = timestamp_us;
  pbl_sensor_report(&s_dev->sensor, &batch);
}

//! Report the frames queued in the FIFO, as many as there are buffers for: the buf_ready
//! operation drains the rest.
static void prv_drain_fifo(void) {
  s_drain_pending = false;

  uint8_t src = 0U;
  if (!prv_read(REG_FIFO_SRC, &src, 1U)) {
    return;
  }
  if (src & FIFO_SRC_OVRN) {
    PBL_LOG_WRN("LIS3DH FIFO overrun");
  }
  uint16_t frames = (src & FIFO_SRC_OVRN) ? LIS3DH_BATCH_MAX : (src & FIFO_SRC_FSS);
  const uint64_t last_us = pbl_uptime_us();

  if (frames > 0U) {
    (void)pbl_sensor_rate_update(&s_rate, last_us, frames);
  }

  while (frames > 0U) {
    uint16_t size;
    uint8_t *buf = pbl_sensor_buf_alloc(&s_dev->sensor, &size);

    if (buf == nullptr) {
      PBL_LOG_DBG("No free buffer, leaving frames in the FIFO");
      s_drain_pending = true;
      break;
    }

    const uint16_t n = PBL_MIN(frames, size / LIS3DH_FRAME_SIZE);

    // In FIFO mode the address wraps back to OUT_X_L after each frame.
    if (!prv_read(REG_OUT_X_L, buf, n * LIS3DH_FRAME_SIZE)) {
      pbl_sensor_buf_free(&s_dev->sensor, buf);
      break;
    }
    frames -= n;
    prv_report(buf, n, last_us - (uint64_t)frames * s_rate.interval_us);
  }
}

static void prv_handle_data(void) {
  s_data_work_pending = false;
  if (!s_sampling || s_num_frames == 0U) {
    return;
  }
  if (s_num_frames > 1U) {
    prv_drain_fifo();
    return;
  }

  uint8_t *buf = pbl_sensor_buf_alloc(&s_dev->sensor, nullptr);
  if (buf == nullptr) {
    return;
  }
  if (!prv_read(REG_OUT_X_L, buf, LIS3DH_FRAME_SIZE)) {
    pbl_sensor_buf_free(&s_dev->sensor, buf);
    return;
  }
  (void)pbl_sensor_rate_update(&s_rate, s_int1_time_us, 1U);
  prv_report(buf, 1U, s_int1_time_us);
}

static void prv_handle_shake(void) {
  s_shake_work_pending = false;
  uint8_t src = 0U;
  if (!s_shake_enabled || !prv_read(REG_CLICK_SRC, &src, 1U) || !(src & CLICK_SRC_IA)) {
    return;
  }
  // Chip axes are bits 0-2 (X, Y, Z); report the first.
  for (uint8_t axis = 0U; axis < 3U; axis++) {
    if (src & (1U << axis)) {
      const struct pbl_sensor_event event = {
        .type = PBL_SENSOR_EVENT_SHAKE,
        .mod = (enum pbl_sensor_mod)(PBL_SENSOR_MOD_X + axis),
        .direction = (src & CLICK_SRC_SIGN) ? -1 : 1,
        .timestamp_us = s_int2_time_us,
      };
      pbl_sensor_report_event(&s_dev->sensor, &event);
      return;
    }
  }
}

static void prv_int1_handler(void) {
  if (!s_data_work_pending) {
    s_data_work_pending = true;
    s_int1_time_us = pbl_uptime_us();
    prv_queue_work_from_isr(prv_handle_data);
  }
}

static void prv_int2_handler(void) {
  if (!s_shake_work_pending) {
    s_shake_work_pending = true;
    s_int2_time_us = pbl_uptime_us();
    prv_queue_work_from_isr(prv_handle_shake);
  }
}

static int prv_init(const struct pbl_sensor *sensor) {
  uint8_t whoami = 0U;

  s_dev = PBL_CONTAINER_OF(sensor, const struct pbl_lis3dh, sensor);
  s_shake_threshold = PBL_MIN(s_dev->shake_threshold, CLICK_THS_MAX);

  prv_read(REG_WHO_AM_I, &whoami, 1U);
  s_present = (whoami == WHO_AM_I_VAL);
  if (!s_present) {
    PBL_LOG_ERR("LIS3DH whoami 0x%x, expecting 0x%x", whoami, WHO_AM_I_VAL);
    return -ENODEV;
  }

  // Block data update, +/-4 g, high resolution; interrupts active high.
  prv_write(REG_CTRL4, CTRL4_BDU | CTRL4_FS_4G | CTRL4_HR);
  pbl_gpio_configure(&s_dev->int1, PBL_GPIO_INPUT);
  pbl_gpio_configure(&s_dev->int2, PBL_GPIO_INPUT);
  exti_configure_pin(prv_exti(&s_dev->int1), ExtiTrigger_Rising, prv_int1_handler);
  exti_configure_pin(prv_exti(&s_dev->int2), ExtiTrigger_Rising, prv_int2_handler);
  pbl_sensor_rate_reset(&s_rate, 1000000U / s_data_hz);
  prv_configure();

  return 0;
}

//! Read the output registers, powering the chip up for one frame if off.
static bool prv_read_outputs(uint8_t frame[LIS3DH_FRAME_SIZE]) {
  const bool powered = prv_active_hz() != 0U;
  if (!powered) {
    // One frame at 100 Hz: 1 ms to start, then 10 ms per frame.
    prv_write(REG_CTRL1, (uint8_t)(prv_odr_bits(100U) << 4) | CTRL1_XYZ_EN);
    pbl_sleep_ms(12);
  }
  const bool ok = prv_read(REG_OUT_X_L, frame, LIS3DH_FRAME_SIZE);
  if (!powered) {
    prv_write(REG_CTRL1, 0x00U);
  }
  return ok;
}

static int prv_read_frame(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                          struct pbl_sensor_frame *frame) {
  if (!s_present) {
    return -ENODEV;
  }

  frame->chans = pbl_lis3dh_chans;
  frame->num_chans = PBL_ARRAY_SIZE(pbl_lis3dh_chans);
  if (s_sampling && s_num_frames > 1U) {
    // Reading the outputs would pop the FIFO: report what is queued and give the newest frame.
    prv_drain_fifo();
    memcpy(frame->data, s_last_frame, LIS3DH_FRAME_SIZE);
    frame->timestamp_us = s_last_us;
    return 0;
  }
  if (!prv_read_outputs(frame->data)) {
    return -EIO;
  }
  frame->timestamp_us = pbl_uptime_us();

  return 0;
}

//! Frames to batch for the report latency at the data rate, 0 when not sampling.
static uint16_t prv_latency_frames(void) {
  if (!s_sampling) {
    return 0U;
  }

  return pbl_sensor_latency_to_frames(s_latency_us, 1000000U / s_data_hz, LIS3DH_BATCH_MAX);
}

//! Apply the rate and batching, reporting what was queued under the old ones first.
static void prv_update(bool sampling, uint32_t hz) {
  if (s_sampling && s_num_frames > 1U) {
    prv_drain_fifo();
  }
  s_sampling = sampling;
  s_data_hz = hz;
  s_num_frames = prv_latency_frames();
  prv_configure();
}

static int prv_set_sampling_interval(uint32_t interval_us) {
  if (interval_us == 0U) {
    prv_update(false, s_data_hz);
    return 0;
  }

  // The longest interval no longer than asked for, else the shortest.
  uint32_t hz = s_rates[PBL_ARRAY_SIZE(s_rates) - 1].hz;
  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_rates); i++) {
    if (1000000U / s_rates[i].hz <= interval_us) {
      hz = s_rates[i].hz;
      break;
    }
  }
  if (!s_sampling || hz != s_data_hz) {
    prv_update(true, hz);
  }

  return 0;
}

static int32_t prv_applied_latency(void) {
  if (s_latency_us < 0 || !s_sampling) {
    return s_latency_us;
  }

  return (int32_t)(s_num_frames * (1000000U / s_data_hz));
}

static int prv_attr_set(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                        enum pbl_sensor_attr attr, int32_t *val) {
  int ret;

  switch (attr) {
    case PBL_SENSOR_ATTR_SAMPLING_FREQUENCY:
      if (*val < 0) {
        return -EINVAL;
      }
      ret = prv_set_sampling_interval((*val == 0) ? 0U : pbl_sensor_mhz_to_us(*val));
      if (ret == 0 && *val != 0) {
        *val = (int32_t)(s_data_hz * 1000U);
      }
      return ret;
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      s_latency_us = (*val < 0) ? PBL_SENSOR_LATENCY_NONE : *val;
      if (prv_latency_frames() != s_num_frames) {
        prv_update(s_sampling, s_data_hz);
      }
      *val = prv_applied_latency();
      return 0;
    default:
      return -ENOTSUP;
  }
}

static int prv_attr_get(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                        enum pbl_sensor_attr attr, int32_t *val) {
  switch (attr) {
    case PBL_SENSOR_ATTR_SAMPLING_FREQUENCY:
      *val = s_sampling ? (int32_t)(s_data_hz * 1000U) : 0;
      return 0;
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      *val = prv_applied_latency();
      return 0;
    case PBL_SENSOR_ATTR_BATCH_MAX:
      *val = LIS3DH_BATCH_MAX;
      return 0;
    case PBL_SENSOR_ATTR_RANGE:
      *val = (int32_t)(((int64_t)LIS3DH_RANGE_MG * 196133 + 10000) / 20000);
      return 0;
    default:
      return -ENOTSUP;
  }
}

static int prv_attr_get_avail(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                              enum pbl_sensor_attr attr, struct pbl_sensor_attr_avail *avail) {
  if (attr != PBL_SENSOR_ATTR_SAMPLING_FREQUENCY) {
    return -ENOTSUP;
  }

  *avail = (struct pbl_sensor_attr_avail){
    .kind = PBL_SENSOR_AVAIL_LIST,
    .num = PBL_ARRAY_SIZE(s_freqs_mhz),
    .vals = s_freqs_mhz,
  };

  return 0;
}

static int prv_flush(const struct pbl_sensor *sensor) {
  if (s_sampling && s_num_frames > 1U) {
    prv_drain_fifo();
  }

  return 0;
}

static void prv_buf_ready(const struct pbl_sensor *sensor) {
  if (s_drain_pending && s_sampling && s_num_frames > 1U) {
    prv_drain_fifo();
  }
}

static int prv_set_event(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                         bool on) {
  if (type != PBL_SENSOR_EVENT_SHAKE) {
    return -ENOTSUP;
  }
  if (on != s_shake_enabled) {
    s_shake_enabled = on;
    prv_update(s_sampling, s_data_hz);
  }

  return 0;
}

static int prv_event_attr_set(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                              enum pbl_sensor_event_attr attr, int32_t *val) {
  if (type != PBL_SENSOR_EVENT_SHAKE || attr != PBL_SENSOR_EVENT_ATTR_THRESHOLD) {
    return -ENOTSUP;
  }

  s_shake_threshold = prv_click_threshold_reg(*val);
  if (s_present) {
    prv_write(REG_CLICK_THS, CLICK_THS_LIR | s_shake_threshold);
  }
  *val = prv_click_threshold_mm_s2(s_shake_threshold);

  return 0;
}

static int prv_event_attr_get(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                              enum pbl_sensor_event_attr attr, int32_t *val) {
  if (type != PBL_SENSOR_EVENT_SHAKE || attr != PBL_SENSOR_EVENT_ATTR_THRESHOLD) {
    return -ENOTSUP;
  }

  *val = prv_click_threshold_mm_s2(s_shake_threshold);

  return 0;
}

const struct pbl_sensor_ops pbl_lis3dh_ops = {
  .init = prv_init,
  .read = prv_read_frame,
  .attr_set = prv_attr_set,
  .attr_get = prv_attr_get,
  .attr_get_avail = prv_attr_get_avail,
  .set_event = prv_set_event,
  .event_attr_set = prv_event_attr_set,
  .event_attr_get = prv_event_attr_get,
  .flush = prv_flush,
  .buf_ready = prv_buf_ready,
};
