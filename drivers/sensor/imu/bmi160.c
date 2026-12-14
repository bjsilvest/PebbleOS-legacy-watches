/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include "bmi160_private.h"
#include "bmi160_regs.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <pbl/board.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/sensor/imu/bmi160.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

PBL_LOG_MODULE_DEFINE(driver_imu_bmi160, CONFIG_DRIVER_SENSOR_IMU_LOG_LEVEL);

#define BMI160_DEBUG 0

#if BMI160_DEBUG
#define BMI160_DBG(msg, ...)       \
  do {                             \
    PBL_LOG_DBG(msg, __VA_ARGS__); \
  } while (0)
#else
#define BMI160_DBG(msg, ...)
#endif

#define NUM_AVERAGED_SAMPLES (4)

// The range the part runs at
#define BMI160_RANGE_MG 4000

// Raw words to um/s2 at the range, 1 mg being 9806.65 um/s2
#define BMI160_UMS2_NUM (BMI160_RANGE_MG / 1000 * 9806650)
#define BMI160_UMS2_DEN 32768

#define BMI160_CHAN(mod, offset)                                                         \
  PBL_SENSOR_CHAN(PBL_SENSOR_ACCEL, mod, offset, PBL_SENSOR_FMT_S16_LE, BMI160_UMS2_NUM, \
                  BMI160_UMS2_DEN, -6, 0)

const struct pbl_sensor_chan pbl_bmi160_chans[3] = {
  BMI160_CHAN(PBL_SENSOR_MOD_X, 0),
  BMI160_CHAN(PBL_SENSOR_MOD_Y, 2),
  BMI160_CHAN(PBL_SENSOR_MOD_Z, 4),
};

// Any-motion threshold steps are the range over 512, in mg: steps to mm/s2, 1 mg being
// 196133 / 20000 mm/s2
#define BMI160_ANYM_STEP_NUM ((int64_t)BMI160_RANGE_MG * 196133)
#define BMI160_ANYM_STEP_DEN ((int64_t)512 * 20000)

// Sampling frequencies in millihertz, ascending
static const int32_t s_freqs_mhz[] = {12500, 25000, 50000, 100000, 200000, 400000, 800000, 1600000};

// The single instance, for interrupt and work contexts
static const struct pbl_bmi160 *s_dev;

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

static BMI160AccelPowerMode s_accel_power_mode = BMI160_Accel_Mode_Suspend;
static BMI160GyroPowerMode s_gyro_power_mode = BMI160_Gyro_Mode_Suspend;

static bool s_accel_outstanding_motion_work = false;
static bool s_accel_outstanding_data_work = false;
static bool s_fifo_in_use = false;
static bool s_data_int_enabled = false;
//! Frames batched before a report: 0 none, 1 each one on data ready, more through the FIFO.
static uint16_t s_num_frames;
//! Report latency asked for, in microseconds, or PBL_SENSOR_LATENCY_NONE.
static int32_t s_latency_us = PBL_SENSOR_LATENCY_NONE;
//! A FIFO drain stopped for lack of a buffer.
static bool s_drain_pending;
//! Sampling interval applied to the part.
static uint32_t s_interval_us;
//! Sampling interval measured from the time of the frames.
static struct pbl_sensor_rate s_rate;
//! Time of the last INT1 interrupt, in microseconds of uptime.
static uint64_t s_int1_time_us;

//! Any-motion threshold register value in use.
static uint8_t s_shake_threshold;

static bool s_double_tap_detection_enabled = false;
static bool s_shake_detection_enabled = false;

// Accelerometer configuration criteria
// Each operating mode can be enabled and disabled independently from each other and the driver
// will configure the accelerometer in the highest power mode and with the highest sampling rate
// required according which operating modes are enabled and what the requirements are thereof.

typedef enum {
  AccelOperatingModeData,
  AccelOperatingModeShakeDetection,
  AccelOperatingModeDoubleTapDetection,

  AccelOperatingMode_Num,
} AccelOperatingMode;

static struct {
  bool enabled;
  BMI160SampleRate sample_interval;
} s_operating_states[] = {
  [AccelOperatingModeData] =
      {
        .enabled = false,
        .sample_interval = BMI160SampleRate_25_HZ,
      },
  [AccelOperatingModeShakeDetection] =
      {
        .enabled = false,
        .sample_interval = BMI160SampleRate_25_HZ,
      },
  [AccelOperatingModeDoubleTapDetection] = {
    .enabled = false,
    .sample_interval = BMI160SampleRate_200_HZ,
  },
};

static void bmi160_set_accel_power_mode(BMI160AccelPowerMode mode);

static void prv_write_reg(uint8_t reg, uint8_t value) {
  bmi160_write_reg(reg, value);
  // Wait 2 us (active mode) or 450 us (suspend mode) before issuing the next read or write
  // command.
  if (s_accel_power_mode == BMI160_Accel_Mode_Normal ||
      s_gyro_power_mode == BMI160_Gyro_Mode_Normal) {
    pbl_busy_wait_us(5);
  } else {
    pbl_sleep_ms(2); // must sleep >= 450us
  }
}

static void prv_burst_read(uint8_t reg, void *buf, size_t len) {
  bmi160_begin_burst(reg | BMI160_READ_FLAG);
  bmi160_burst_read(buf, len);
  bmi160_end_burst();
}

static void prv_read_modify_write(uint8_t reg, uint8_t value, uint8_t mask) {
  uint8_t new_val = bmi160_read_reg(reg);
  new_val &= ~mask;
  new_val |= value;
  prv_write_reg(reg, new_val);
}

static void prv_run_command(uint8_t command) {
  prv_write_reg(BMI160_REG_CMD, command);
  if (command == BMI160_CMD_SOFTRESET) {
    s_accel_power_mode = BMI160_Accel_Mode_Suspend;
    s_gyro_power_mode = BMI160_Gyro_Mode_Suspend;
  }
}

static int32_t prv_anym_threshold_mm_s2(uint8_t reg) {
  return (int32_t)((reg * BMI160_ANYM_STEP_NUM + BMI160_ANYM_STEP_DEN / 2) / BMI160_ANYM_STEP_DEN);
}

static uint8_t prv_anym_threshold_reg(int32_t mm_s2) {
  int64_t reg =
      (PBL_MAX(mm_s2, 0) * BMI160_ANYM_STEP_DEN + BMI160_ANYM_STEP_NUM / 2) / BMI160_ANYM_STEP_NUM;

  return (uint8_t)PBL_MIN(reg, UINT8_MAX);
}

static uint32_t prv_sensortime_to_timestamp(uint8_t sensor_time[3]) {
  return (sensor_time[0] | (sensor_time[1] << 8) | (sensor_time[2] << 16));
}

static uint32_t prv_get_min_sampling_interval_us(void) {
  BMI160SampleRate sample_rate_max = BMI160SampleRate_12p5_HZ;
  for (uint32_t i = 0; i < PBL_ARRAY_SIZE(s_operating_states); i++) {
    if (s_operating_states[i].enabled) {
      // use MIN because sample rate enum value is actually the sampling interval in us
      sample_rate_max = PBL_MIN(sample_rate_max, s_operating_states[i].sample_interval);
    }
  }
  return (uint32_t)sample_rate_max;
}

// Determine the bit that flips when the sample is collected (as sensor events are synchronous to
// this register)
static uint8_t prv_get_sample_collection_bit(void) {
  return (31 - (__builtin_clz(s_interval_us / BMI160_SENSORTIME_RESOLUTION_US)));
}

// Converts BMI160 sensortime data to the time since the last sample (units incremented every
// 39us)
static uint32_t prv_get_time_since_sample(uint8_t sensor_time[3]) {
  uint32_t sensor_timestamp = prv_sensortime_to_timestamp(sensor_time);

  uint8_t sample_time_bit = prv_get_sample_collection_bit();

  return (sensor_timestamp & ((0x1 << sample_time_bit) - 1)) * BMI160_SENSORTIME_RESOLUTION_US;
}

// determines if a new sample was collected between the two sensor timestamps provided
static bool prv_new_sample_collected(uint8_t sensor_timestamp_before[3],
                                     uint8_t sensor_timestamp_after[3]) {
  uint32_t start_time = prv_sensortime_to_timestamp(sensor_timestamp_before);
  uint32_t end_time = prv_sensortime_to_timestamp(sensor_timestamp_after);

  uint32_t sample_time_bit = prv_get_sample_collection_bit();

  // see if the upper bits oveflowed
  uint32_t upper_bits_mask = ~((0x1 << sample_time_bit) - 1);
  start_time &= upper_bits_mask;
  end_time &= upper_bits_mask;

  return (start_time != end_time);
}

// Converts the sensor time from the BMI160 captured at the time the sample was collected to the
// uptime it was collected at
static uint64_t prv_get_sample_time_us(uint8_t sensor_time[3]) {
  uint64_t curr_time_us = pbl_uptime_us();

  uint32_t time_since_data_collection_us = prv_get_time_since_sample(sensor_time);
  BMI160_DBG("%" PRIu32 " us delay since sample was collected", time_since_data_collection_us);

  return (curr_time_us - time_since_data_collection_us);
}

//! The data registers and the sensor time: the frame, then the time it was sampled at.
static uint64_t prv_read_curr_accel_data(uint8_t frame[BMI160_FRAME_SIZE]) {
  uint8_t res[9]; /* x, y, z & timestamp */

  prv_burst_read(BMI160_REG_ACC_X_LSB, res, sizeof(res));
  memcpy(frame, res, BMI160_FRAME_SIZE);

  return prv_get_sample_time_us(&res[6]);
}

//! The axis, in the sensor frame, an interrupt saw first, and its direction.
static enum pbl_sensor_mod prv_get_axis_direction(uint8_t int2_status, uint8_t sign_mask,
                                                  uint8_t first_x, int8_t *direction) {
  *direction = ((int2_status & sign_mask) == 0) ? 1 : -1;

  for (uint8_t axis = 0U; axis < 3U; axis++) {
    if ((int2_status & (first_x << axis)) != 0) {
      return (enum pbl_sensor_mod)(PBL_SENSOR_MOD_X + axis);
    }
  }

  BMI160_DBG("No Axis?: 0x%" PRIx8, int2_status);
  return PBL_SENSOR_MOD_X;
}

static void prv_dump_int_stats(void);

static void prv_handle_motion_interrupts(void) {
  struct pbl_sensor_event event = {.timestamp_us = s_int1_time_us};

  s_accel_outstanding_motion_work = false;
  // Interestingly, the status registers for tap interrupts are updated _after_ the EXTI fires.
  // Low power mode toggles between suspend and normal mode. I believe the updates to the
  // registers only occur during the run cycles which occur at an interval dependent on the
  // sampling frequency
  bool toggled_power_mode = (s_accel_power_mode == BMI160_Accel_Mode_Low);
  if (toggled_power_mode) {
    bmi160_set_accel_power_mode(BMI160_Accel_Mode_Normal);
  }

  uint8_t int0_status = bmi160_read_reg(BMI160_REG_INT_STATUS_0);
  uint8_t int2_status = bmi160_read_reg(BMI160_REG_INT_STATUS_2);
  prv_run_command(BMI160_CMD_INT_RESET);

  bool anymotion = ((int0_status & BMI160_INT_STATUS_0_ANYM_MASK) != 0);
  if (anymotion) {
    event.type = PBL_SENSOR_EVENT_SHAKE;
    event.mod = prv_get_axis_direction(int2_status, BMI160_INT_STATUS_2_ANYM_SIGN,
                                       BMI160_INT_STATUS_2_ANYM_FIRST_X, &event.direction);
    BMI160_DBG("Anymotion on axis %d in direction %d", event.mod, event.direction);
    pbl_sensor_report_event(&s_dev->sensor, &event);
  }

  bool double_tap = ((int0_status & BMI160_INT_STATUS_0_D_TAP_MASK) != 0);
  if (double_tap) {
    event.type = PBL_SENSOR_EVENT_DOUBLE_TAP;
    event.mod = prv_get_axis_direction(int2_status, BMI160_INT_STATUS_2_TAP_SIGN,
                                       BMI160_INT_STATUS_2_TAP_FIRST_X, &event.direction);
    BMI160_DBG("Double tap on axis %d in direction %d", event.mod, event.direction);
    pbl_sensor_report_event(&s_dev->sensor, &event);
  } else if (!anymotion) {
    BMI160_DBG("Wahh, no motion/tap?: INT0: 0x%" PRIx8 ", INT2: 0x%" PRIx8, int0_status,
               int2_status);
    prv_dump_int_stats();
  }

  if (toggled_power_mode) {
    bmi160_set_accel_power_mode(BMI160_Accel_Mode_Low);
  }
}

static void prv_dump_int_stats(void) {
  for (uint8_t addr = 0x1b; addr <= 0x1f; addr++) {
    BMI160_DBG("0x%" PRIx8 " = 0x%" PRIx8, addr, bmi160_read_reg(addr));
  }
  BMI160_DBG("Latched = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_LATCH));
  BMI160_DBG("Err reg = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_ERR));
  BMI160_DBG("INT_MAP[0] = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_MAP_0));
  BMI160_DBG("INT_MAP[1] = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_MAP_1));
  BMI160_DBG("INT_EN[0] = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_EN_0));
  BMI160_DBG("INT_EN[1] = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_EN_1));
}

// should be servicing tap/motion interrupts
static void bmi160_IRQ1_handler(void) {
  if (!s_accel_outstanding_motion_work) {
    s_accel_outstanding_motion_work = true;
    s_int1_time_us = pbl_uptime_us();
    prv_queue_work_from_isr(prv_handle_motion_interrupts);
  } else {
    BMI160_DBG("%s", "We fell behind on motion interrupt handling!");
  }
}

static uint16_t prv_get_current_fifo_length_and_timestamp(uint64_t *timestamp_us) {
  int retries = 0;
  while (retries < 10) {
    uint8_t ts_before[3], ts_after[3];

    // We want to find the timestamp of the latest sample in the fifo so:
    //   1. read the current sensor timestamp
    //   2. read the current length of the fifo
    //   3. read the sensor timestamp again
    // Since new sample collection is synchronous with a particular bit of the sensor timestamp,
    // we can see if that bit overflowed between 1 & 3 to see if a new sample was appended.
    // Continue this process until there is no overflow between the readings in 1 & 3.

    prv_burst_read(BMI160_REG_SENSORTIME_0, &ts_before[0], sizeof(ts_before));
    uint64_t sample_time_before = prv_get_sample_time_us(ts_before);
    uint16_t num_bytes = bmi160_read_16bit_reg(BMI160_REG_FIFO_LENGTH_LSB);
    prv_burst_read(BMI160_REG_SENSORTIME_0, &ts_after[0], sizeof(ts_after));

    // check to see if we rolled
    if (!prv_new_sample_collected(ts_before, ts_after)) {
      *timestamp_us = sample_time_before;
      return num_bytes;
    }

    retries++;
  };

  PBL_LOG_ERR("Could not read the FIFO length");
  return 0;
}

static void prv_report(uint8_t *buf, uint16_t num_frames, uint64_t timestamp_us) {
  const struct pbl_sensor_batch batch = {
    .data = buf,
    .chans = pbl_bmi160_chans,
    .num_chans = PBL_ARRAY_SIZE(pbl_bmi160_chans),
    .stride = BMI160_FRAME_SIZE,
    .num_frames = num_frames,
    .timestamp_us = timestamp_us,
    .interval_us = s_rate.interval_us,
  };

  pbl_sensor_report(&s_dev->sensor, &batch);
}

//! Report the frames queued in the FIFO, as many as there are buffers for: the buf_ready
//! operation drains the rest.
static void prv_drain_fifo(void) {
  s_drain_pending = false;

  // we can't drain the fifo if we are in low power mode so we have to temporarily enter normal
  // mode
  bool was_low_power = (s_accel_power_mode == BMI160_Accel_Mode_Low);
  if (was_low_power) {
    bmi160_set_accel_power_mode(BMI160_Accel_Mode_Normal);
  }

  uint64_t last_frame_time = 0;
  uint16_t len = prv_get_current_fifo_length_and_timestamp(&last_frame_time);
  uint16_t frames = len / BMI160_FRAME_SIZE;

  BMI160_DBG("Reading %d bytes", len);

  if (frames > 0U) {
    (void)pbl_sensor_rate_update(&s_rate, last_frame_time, frames);
  }

  while (frames > 0U) {
    uint16_t size;
    uint8_t *buf = pbl_sensor_buf_alloc(&s_dev->sensor, &size);

    if (buf == nullptr) {
      PBL_LOG_DBG("No free buffer, leaving samples in the FIFO");
      s_drain_pending = true;
      break;
    }

    uint16_t n = PBL_MIN(frames, size / BMI160_FRAME_SIZE);

    prv_burst_read(BMI160_REG_FIFO_DATA, buf, n * BMI160_FRAME_SIZE);
    frames -= n;
    prv_report(buf, n, last_frame_time - (uint64_t)frames * s_rate.interval_us);
  }

  if (was_low_power) {
    bmi160_set_accel_power_mode(BMI160_Accel_Mode_Low);
  }
}

static void prv_handle_data(void) {
  s_accel_outstanding_data_work = false;

  // if the task draining the fifo gets swapped out for a long enough duration, its possible the
  // fifo watermark interrupt may fire multiple times. Once the task finishes draining the fifo,
  // the interrupt will be cleared but a fifo drain callback could have already been scheduled so
  // don't check the interrupt status
  if (s_fifo_in_use) {
    // INT2 is level triggered but the EXTI only sees rising edges: drain until the watermark is
    // clear, or no new edge comes and sampling stalls.
    for (int i = 0; i < 4 && !s_drain_pending; i++) {
      prv_drain_fifo();
      if (pbl_gpio_get(&s_dev->int2) <= 0) {
        break;
      }
    }
    return;
  }

  if (!s_data_int_enabled) {
    return;
  }

  // the int_status for drdy is not latched so we check the status register instead to confirm
  // new data accel data is available
  uint8_t status = bmi160_read_reg(BMI160_REG_STATUS);
  if ((status & BMI160_STATUS_DRDY_ACC_MASK) != 0) {
    uint8_t *buf = pbl_sensor_buf_alloc(&s_dev->sensor, nullptr);

    if (buf == nullptr) {
      return;
    }

    uint64_t timestamp_us = prv_read_curr_accel_data(buf);

    (void)pbl_sensor_rate_update(&s_rate, timestamp_us, 1U);
    prv_report(buf, 1U, timestamp_us);
  } else {
    BMI160_DBG("Unexpected int status: 0x%" PRIx8 " 0x%x", bmi160_read_reg(BMI160_REG_INT_STATUS_1),
               status);
  }
}

static void bmi160_IRQ2_handler(void) {
  if (!s_accel_outstanding_data_work) {
    s_accel_outstanding_data_work = true;
    prv_queue_work_from_isr(prv_handle_data);
  } else {
    BMI160_DBG("%s", "We fell behind on data handling");
  }
}

// in order to actually enter 'low power' mode, we have to set up accel to do undersampling. The
// more samples we use for one reading, the higher the power consumption but the lower the RMS
// noise
static void prv_accel_enable_undersampling(bool enable) {
  const uint8_t acc_us_bwp_mask = (BMI160_ACC_CONF_ACC_BWP_MASK << BMI160_ACC_CONF_ACC_BWP_SHIFT) |
                                  (BMI160_ACC_CONF_ACC_US_MASK << BMI160_ACC_CONF_ACC_US_SHIFT);

  uint8_t acc_us_bwp;
  if (!enable) {
    acc_us_bwp = 0x2 << BMI160_ACC_CONF_ACC_BWP_SHIFT;
  } else {
    static_assert(NUM_AVERAGED_SAMPLES <= 128, "Number of averaged samples must be <= 128");
    const uint8_t acc_bwp = 31 - __builtin_clz((uint32_t)NUM_AVERAGED_SAMPLES);
    acc_us_bwp = (0x1 << BMI160_ACC_CONF_ACC_US_SHIFT) | (acc_bwp << BMI160_ACC_CONF_ACC_BWP_SHIFT);
  }

  prv_read_modify_write(BMI160_REG_ACC_CONF, acc_us_bwp, acc_us_bwp_mask);
}

// Operating modes that need the interrupt pins: data (FIFO watermark or data ready on INT2), shake
// and double tap (INT1).
static uint8_t s_interrupt_users;

static void prv_update_accel_interrupts(bool use, AccelOperatingMode mode) {
  const struct pbl_gpio *ints[] = {&s_dev->int1, &s_dev->int2};
  const bool was_enabled = (s_interrupt_users != 0);

  if (use) {
    s_interrupt_users |= (1 << mode);
  } else {
    s_interrupt_users &= ~(1 << mode);
  }
  const bool enable = (s_interrupt_users != 0);
  if (enable == was_enabled) {
    return;
  }

  for (unsigned int i = 0; i < PBL_ARRAY_SIZE(ints); i++) {
    uint8_t int_cfg = 0;
    uint8_t int_mask = 0xf << (i * 4);
    if (enable) {
      int_cfg = 0xA << (i * 4); // INT EN, Push-Pull, Active High, Level Triggered
      exti_enable(pbl_exti_stm32_config(ints[i]));
    } else { // disable
      exti_disable(pbl_exti_stm32_config(ints[i]));
    }

    prv_read_modify_write(BMI160_REG_INT_OUT_CTRL, int_cfg, int_mask);
    BMI160_DBG("INT_OUT_CTRL = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_OUT_CTRL));
  }
}

static bool bmi160_query_whoami(void) {
  uint8_t whoami = bmi160_read_reg(BMI160_REG_CHIP_ID);
  PBL_LOG_DBG("Read BMI160 whoami byte 0x%" PRIx8 ", expecting 0x%" PRIx8, whoami, BMI160_CHIP_ID);
  return (whoami == BMI160_CHIP_ID);
}

static void bmi160_set_accel_power_mode(BMI160AccelPowerMode mode) {
  uint8_t status = 0;

  int retries = 10;
  prv_run_command(BMI160_CMD_ACC_SET_PMU_MODE | mode);
  while (retries--) {
    // Takes 3.2 to 3.8ms according to datasheet
    status = bmi160_read_reg(BMI160_REG_PMU_STATUS) >> 4;
    if (status == mode) {
      break;
    }
    BMI160_DBG("ACCEL: want mode %d, actual %d", mode, status);
  }
  s_accel_power_mode = mode;
  BMI160_DBG("PMU_STATUS: 0x%x ACC_CONF: 0x%x", bmi160_read_reg(BMI160_REG_PMU_STATUS),
             bmi160_read_reg(BMI160_REG_ACC_CONF));
}

static int prv_init(const struct pbl_sensor *sensor) {
  s_dev = PBL_CONTAINER_OF(sensor, const struct pbl_bmi160, sensor);
  s_shake_threshold = s_dev->shake_threshold;

  bmi160_spi_init();

  pbl_gpio_configure(&s_dev->int1, PBL_GPIO_INPUT);
  pbl_gpio_configure(&s_dev->int2, PBL_GPIO_INPUT);

  exti_configure_pin(pbl_exti_stm32_config(&s_dev->int1), ExtiTrigger_Rising, bmi160_IRQ1_handler);
  exti_configure_pin(pbl_exti_stm32_config(&s_dev->int2), ExtiTrigger_Rising, bmi160_IRQ2_handler);

  bmi160_enable_spi_mode();
  if (!bmi160_query_whoami()) {
    // e.g. under emulation; leave it alone rather than crash.
    return -ENODEV;
  }
  prv_run_command(BMI160_CMD_SOFTRESET);
  bmi160_enable_spi_mode();

  prv_write_reg(BMI160_REG_ACC_RANGE, BMI160_ACC_RANGE_4G);

  bmi160_set_accel_power_mode(BMI160_Accel_Mode_Normal);

  s_interval_us = prv_get_min_sampling_interval_us();
  pbl_sensor_rate_reset(&s_rate, s_interval_us);

  return 0;
}

static BMI160AccODR prv_get_odr(BMI160SampleRate sample_rate) {
  // sample rate = 100 / 2^(8- val(acc_odr))

  BMI160AccODR acc_odr = 0;
  if (BMI160SampleRate_12p5_HZ == sample_rate) {
    acc_odr = BMI160AccODR_12p5_HZ;
  } else if (BMI160SampleRate_25_HZ == sample_rate) {
    acc_odr = BMI160AccODR_25_HZ;
  } else if (BMI160SampleRate_50_HZ == sample_rate) {
    acc_odr = BMI160AccODR_50_HZ;
  } else if (BMI160SampleRate_100_HZ == sample_rate) {
    acc_odr = BMI160AccODR_100_HZ;
  } else if (BMI160SampleRate_200_HZ == sample_rate) {
    acc_odr = BMI160AccODR_200_HZ;
  } else if (BMI160SampleRate_400_HZ == sample_rate) {
    acc_odr = BMI160AccODR_400_HZ;
  } else if (BMI160SampleRate_800_HZ == sample_rate) {
    acc_odr = BMI160AccODR_800_HZ;
  } else { // any interval < min supported must saturate to 1600Hz
    acc_odr = BMI160AccODR_1600_HZ;
  }

  return acc_odr;
}

static BMI160SampleRate prv_get_supported_sample_rate(uint32_t interval_us) {
  BMI160SampleRate sample_rate;
  if (BMI160SampleRate_12p5_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_12p5_HZ;
  } else if (BMI160SampleRate_25_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_25_HZ;
  } else if (BMI160SampleRate_50_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_50_HZ;
  } else if (BMI160SampleRate_100_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_100_HZ;
  } else if (BMI160SampleRate_200_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_200_HZ;
  } else if (BMI160SampleRate_400_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_400_HZ;
  } else if (BMI160SampleRate_800_HZ <= interval_us) {
    sample_rate = BMI160SampleRate_800_HZ;
  } else { // any interval < min supported must saturate to 1600Hz
    sample_rate = BMI160SampleRate_1600_HZ;
  }
  return sample_rate;
}

static void prv_configure_accel_sampling(bool enable_int, bool use_fifo) {
  if ((s_data_int_enabled == enable_int) && (s_fifo_in_use == use_fifo)) {
    return; // No changes to make so don't redo writes
  }

  uint8_t map_mask = BMI160_INT_MAP_1_INT2_DATA_READY | BMI160_INT_MAP_1_INT2_FIFO_WATERMARK;
  uint8_t int_en_mask = BMI160_INT_EN_1_DRDY_EN | BMI160_INT_EN_1_FWM_EN;

  uint8_t map_val;
  uint8_t int_en_val;
  if (!enable_int) {
    map_val = int_en_val = 0;
  } else if (!use_fifo) {
    map_val = BMI160_INT_MAP_1_INT2_DATA_READY;
    int_en_val = BMI160_INT_EN_1_DRDY_EN;
  } else {
    map_val = BMI160_INT_MAP_1_INT2_FIFO_WATERMARK;
    int_en_val = BMI160_INT_EN_1_FWM_EN;
  }

  prv_read_modify_write(BMI160_REG_INT_MAP_1, map_val, map_mask);
  prv_read_modify_write(BMI160_REG_INT_EN_1, int_en_val, int_en_mask);

  BMI160_DBG("INT_MAP[1] = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_MAP_1));
  BMI160_DBG("INT_EN[1] = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_INT_EN_1));
  s_data_int_enabled = enable_int;
  s_fifo_in_use = use_fifo;

  prv_update_accel_interrupts(enable_int, AccelOperatingModeData);
}

//! Batch @p num_frames before each report: none, one on data ready, or more through the FIFO.
static void prv_set_num_frames(uint16_t num_frames) {
  // Report what was queued under the previous setting first
  if (s_fifo_in_use) {
    prv_drain_fifo();
  }

  if (num_frames < 2) {
    prv_write_reg(BMI160_REG_FIFO_CONFIG_1, 0); // power down the fifo
  } else {
    // Set the new fifo watermark
    uint8_t fifo_wm = (num_frames * BMI160_FRAME_SIZE) / BMI160_FIFO_WM_UNIT_BYTES;
    prv_write_reg(BMI160_REG_FIFO_CONFIG_0, fifo_wm);
    BMI160_DBG("FWM = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_FIFO_CONFIG_0));

    uint8_t curr_frame_cfg = bmi160_read_reg(BMI160_REG_FIFO_CONFIG_1);
    uint8_t desired_cfg = BMI160_FIFO_CONFIG_1_ACC_EN;

    if (curr_frame_cfg != desired_cfg) {
      prv_run_command(BMI160_CMD_FIFO_FLUSH); // clear any lingering entries
      prv_write_reg(BMI160_REG_FIFO_CONFIG_1, desired_cfg);
    }
  }

  s_num_frames = num_frames;
  prv_configure_accel_sampling(num_frames != 0, num_frames > 1);
}

//! Frames to batch for the report latency at the sampling interval in effect, 0 when not
//! sampling.
static uint16_t prv_latency_frames(void) {
  if (!s_operating_states[AccelOperatingModeData].enabled) {
    return 0U;
  }

  return pbl_sensor_latency_to_frames(s_latency_us, s_interval_us, BMI160_BATCH_MAX);
}

//! Apply the sampling interval the operating modes need, keeping the batching to the report
//! latency.
static void prv_configure_operating_mode(void) {
  const uint32_t interval_us = prv_get_min_sampling_interval_us();

  // Report what was sampled at the old rate before changing it
  if (interval_us != s_interval_us && s_fifo_in_use) {
    prv_drain_fifo();
  }

  uint8_t acc_odr = (uint8_t)prv_get_odr(interval_us);

  // should be able to write the sample range at any time
  prv_read_modify_write(BMI160_REG_ACC_CONF, acc_odr,
                        BMI160_ACC_CONF_ACC_ODR_MASK << BMI160_ACC_CONF_ACC_ODR_SHIFT);

  BMI160_DBG("Set sampling rate to %" PRIu32, (uint32_t)(1000000 / interval_us));

  if (s_accel_power_mode == BMI160_Accel_Mode_Normal) {
    // This should only execute on startup or if the power mode is left in normal power mode for
    // some reason
    prv_accel_enable_undersampling(true);
    bmi160_set_accel_power_mode(BMI160_Accel_Mode_Low);
    BMI160_DBG("%s", "Enable low power mode");
  }

  if (interval_us != s_interval_us) {
    s_interval_us = interval_us;
    pbl_sensor_rate_reset(&s_rate, interval_us);
  }

  const uint16_t frames = prv_latency_frames();
  if (frames != s_num_frames) {
    prv_set_num_frames(frames);
  }
}

static void prv_enable_operating_mode(AccelOperatingMode mode, BMI160SampleRate sample_rate) {
  s_operating_states[mode].enabled = true;
  s_operating_states[mode].sample_interval = sample_rate;
  prv_configure_operating_mode();
}

static void prv_disable_operating_mode(AccelOperatingMode mode) {
  s_operating_states[mode].enabled = false;
  prv_configure_operating_mode();
}

static void prv_enable_shake_detection(void) {
  // don't automatically power-up the gryo when an anymotion interrupt fires!
  prv_write_reg(BMI160_REG_PMU_TRIGGER, 0x0);

  // Enable the anymotion detection interrupt
  uint8_t en_val = BMI160_INT_MAP_ANYMOTION_EN_MASK;
  prv_read_modify_write(BMI160_REG_INT_MAP_0, en_val, en_val);

  // Actually enable the anymotion interrupt
  uint8_t int_en = (BMI160_INT_EN_0_ANYMOTION_Z_EN | BMI160_INT_EN_0_ANYMOTION_Y_EN |
                    BMI160_INT_EN_0_ANYMOTION_X_EN);
  prv_read_modify_write(BMI160_REG_INT_EN_0, int_en, int_en);

  // configure the anymotion interrupt to fire after 4 successcive samples are over the threhold
  // specified
  prv_write_reg(BMI160_REG_INT_MOTION_1, s_shake_threshold);
  prv_write_reg(BMI160_REG_INT_MOTION_0, 0x3 << BMI160_INT_MOTION_1_ANYM_DUR_SHIFT);

  // We temporarily latch the interrupt & do not clear it for anymotion interrupts to limit the
  // number of anymotion interrupts to 1 per / 1.28 seconds
  prv_write_reg(BMI160_REG_INT_LATCH, 0xd);

  prv_enable_operating_mode(AccelOperatingModeShakeDetection, BMI160SampleRate_25_HZ);

  BMI160_DBG("ACC_CONF = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_ACC_CONF));
}

static void prv_disable_shake_detection(void) {
  // don't worry about the configuration registers but disable interrupts generated for taps from
  // the accel

  uint8_t dis_mask = BMI160_INT_MAP_ANYMOTION_EN_MASK;
  prv_read_modify_write(BMI160_REG_INT_MAP_0, 0, dis_mask);

  dis_mask = (BMI160_INT_EN_0_ANYMOTION_X_EN | BMI160_INT_EN_0_ANYMOTION_Y_EN |
              BMI160_INT_EN_0_ANYMOTION_Z_EN);
  prv_read_modify_write(BMI160_REG_INT_EN_0, 0x0, dis_mask);

  prv_disable_operating_mode(AccelOperatingModeShakeDetection);
}

static void prv_enable_double_tap_detection(void) {
  uint8_t tap_0_cfg = (0x1 << BMI160_INT_TAP_QUIET_SHIFT) | // 0 = 20 ms, 1 = 30ms
                      (0x1 << BMI160_INT_TAP_SHOCK_SHIFT) | // 0 = 50 ms, 1 = 75ms
                      (0x4 << BMI160_INT_TAP_DUR_SHIFT);    // 4 = 300 ms
  prv_write_reg(BMI160_REG_INT_TAP_0, tap_0_cfg);

  // 5 bit threshold in steps of 62.5 mg at the 2 g range: calculate the setting for 2 g, then
  // scale to the range
  const uint32_t STEP = 625;
  uint32_t setting = (s_dev->double_tap_threshold / STEP) / (BMI160_RANGE_MG / 2000);
  prv_write_reg(BMI160_REG_INT_TAP_1, (uint8_t)setting);

  // Enable the double tap detection interrupt
  uint8_t en_val = BMI160_INT_MAP_DOUBLE_TAP_EN_MASK;
  prv_read_modify_write(BMI160_REG_INT_MAP_0, en_val, en_val);

  // Actually enable the double tap interrupt
  uint8_t int_en = BMI160_INT_EN_0_D_TAP_EN;
  prv_read_modify_write(BMI160_REG_INT_EN_0, int_en, int_en);

  prv_enable_operating_mode(AccelOperatingModeDoubleTapDetection, BMI160SampleRate_200_HZ);
  BMI160_DBG("ACC_CONF = 0x%" PRIx8, bmi160_read_reg(BMI160_REG_ACC_CONF));
}

static void prv_disable_double_tap_detection(void) {
  uint8_t dis_mask = BMI160_INT_MAP_SINGLE_TAP_EN_MASK | BMI160_INT_MAP_DOUBLE_TAP_EN_MASK;
  prv_read_modify_write(BMI160_REG_INT_MAP_0, 0, dis_mask);

  dis_mask = BMI160_INT_EN_0_S_TAP_EN | BMI160_INT_EN_0_D_TAP_EN;
  prv_read_modify_write(BMI160_REG_INT_EN_0, 0x0, dis_mask);

  prv_disable_operating_mode(AccelOperatingModeDoubleTapDetection);
}

/*
 * Sensor operations
 */

static int prv_read(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                    struct pbl_sensor_frame *frame) {
  // The data registers do not take from the FIFO
  frame->chans = pbl_bmi160_chans;
  frame->num_chans = PBL_ARRAY_SIZE(pbl_bmi160_chans);
  frame->timestamp_us = prv_read_curr_accel_data(frame->data);

  return 0;
}

static int prv_set_sampling_interval(uint32_t interval_us) {
  if (interval_us == 0U) {
    if (s_operating_states[AccelOperatingModeData].enabled) {
      prv_disable_operating_mode(AccelOperatingModeData);
    }
    return 0;
  }

  prv_enable_operating_mode(AccelOperatingModeData, prv_get_supported_sample_rate(interval_us));

  return 0;
}

static int32_t prv_applied_latency(void) {
  if (s_latency_us < 0 || !s_operating_states[AccelOperatingModeData].enabled) {
    return s_latency_us;
  }

  return (int32_t)(s_num_frames * s_interval_us);
}

static int prv_set_latency(int32_t *latency_us) {
  s_latency_us = (*latency_us < 0) ? PBL_SENSOR_LATENCY_NONE : *latency_us;

  const uint16_t frames = prv_latency_frames();
  if (frames != s_num_frames) {
    prv_set_num_frames(frames);
  }

  *latency_us = prv_applied_latency();

  return 0;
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
        *val = pbl_sensor_us_to_mhz(s_interval_us);
      }
      return ret;
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      return prv_set_latency(val);
    default:
      return -ENOTSUP;
  }
}

static int prv_attr_get(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                        enum pbl_sensor_attr attr, int32_t *val) {
  switch (attr) {
    case PBL_SENSOR_ATTR_SAMPLING_FREQUENCY:
      *val = s_operating_states[AccelOperatingModeData].enabled
                 ? pbl_sensor_us_to_mhz(s_interval_us)
                 : 0;
      return 0;
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      *val = prv_applied_latency();
      return 0;
    case PBL_SENSOR_ATTR_BATCH_MAX:
      *val = BMI160_BATCH_MAX;
      return 0;
    case PBL_SENSOR_ATTR_RANGE:
      *val = (int32_t)(((int64_t)BMI160_RANGE_MG * 196133 + 10000) / 20000);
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
  if (s_fifo_in_use) {
    prv_drain_fifo();
  }

  return 0;
}

static void prv_buf_ready(const struct pbl_sensor *sensor) {
  if (s_drain_pending && s_fifo_in_use) {
    prv_drain_fifo();
  }
}

static int prv_set_event(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                         bool on) {
  bool *enabled;
  AccelOperatingMode mode;

  switch (type) {
    case PBL_SENSOR_EVENT_SHAKE:
      enabled = &s_shake_detection_enabled;
      mode = AccelOperatingModeShakeDetection;
      break;
    case PBL_SENSOR_EVENT_DOUBLE_TAP:
      enabled = &s_double_tap_detection_enabled;
      mode = AccelOperatingModeDoubleTapDetection;
      break;
    default:
      return -ENOTSUP;
  }

  PBL_LOG_DBG("Enable event %d: %d", type, on);
  if (*enabled == on) {
    return 0;
  }

  prv_update_accel_interrupts(on, mode);
  if (type == PBL_SENSOR_EVENT_SHAKE) {
    if (on) {
      prv_enable_shake_detection();
    } else {
      prv_disable_shake_detection();
    }
  } else if (on) {
    prv_enable_double_tap_detection();
  } else {
    prv_disable_double_tap_detection();
  }

  *enabled = on;

  return 0;
}

static int prv_event_attr_set(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                              enum pbl_sensor_event_attr attr, int32_t *val) {
  if (type != PBL_SENSOR_EVENT_SHAKE || attr != PBL_SENSOR_EVENT_ATTR_THRESHOLD) {
    return -ENOTSUP;
  }

  s_shake_threshold = prv_anym_threshold_reg(*val);
  prv_write_reg(BMI160_REG_INT_MOTION_1, s_shake_threshold);
  *val = prv_anym_threshold_mm_s2(s_shake_threshold);

  return 0;
}

static int prv_event_attr_get(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                              enum pbl_sensor_event_attr attr, int32_t *val) {
  if (type != PBL_SENSOR_EVENT_SHAKE || attr != PBL_SENSOR_EVENT_ATTR_THRESHOLD) {
    return -ENOTSUP;
  }

  *val = prv_anym_threshold_mm_s2(s_shake_threshold);

  return 0;
}

const struct pbl_sensor_ops pbl_bmi160_ops = {
  .init = prv_init,
  .read = prv_read,
  .attr_set = prv_attr_set,
  .attr_get = prv_attr_get,
  .attr_get_avail = prv_attr_get_avail,
  .set_event = prv_set_event,
  .event_attr_set = prv_event_attr_set,
  .event_attr_get = prv_event_attr_get,
  .flush = prv_flush,
  .buf_ready = prv_buf_ready,
};
