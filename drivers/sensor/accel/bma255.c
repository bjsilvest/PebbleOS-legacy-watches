/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include "bma255_private.h"
#include "bma255_regs.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include <pbl/board.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/sensor/accel/bma255.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

PBL_LOG_MODULE_DEFINE(driver_accel_bma255, CONFIG_DRIVER_SENSOR_ACCEL_LOG_LEVEL);

#define BMA255_DEBUG 0

#if BMA255_DEBUG
#define BMA255_DBG(msg, ...)       \
  do {                             \
    PBL_LOG_DBG(msg, __VA_ARGS__); \
  } while (0)
#else
#define BMA255_DBG(msg, ...)
#endif

// The range the part runs at, its reset one
#define BMA255_RANGE_MG     2000
#define BMA255_PMU_RANGE_2G 0x03

// Raw words to um/s2 at the range, 1 mg being 9806.65 um/s2. The data sits in the upper 12 bits.
#define BMA255_UMS2_NUM (BMA255_RANGE_MG / 1000 * 9806650)
#define BMA255_UMS2_DEN 32768

#define BMA255_CHAN(mod, offset)                                                         \
  PBL_SENSOR_CHAN(PBL_SENSOR_ACCEL, mod, offset, PBL_SENSOR_FMT_S16_LE, BMA255_UMS2_NUM, \
                  BMA255_UMS2_DEN, -6, 0)

const struct pbl_sensor_chan pbl_bma255_chans[3] = {
  BMA255_CHAN(PBL_SENSOR_MOD_X, 0),
  BMA255_CHAN(PBL_SENSOR_MOD_Y, 2),
  BMA255_CHAN(PBL_SENSOR_MOD_Z, 4),
};

// Slope threshold steps are the range over 512, in mg: steps to mm/s2, 1 mg being 196133 / 20000
// mm/s2
#define BMA255_SLOPE_STEP_NUM ((int64_t)BMA255_RANGE_MG * 196133)
#define BMA255_SLOPE_STEP_DEN ((int64_t)512 * 20000)

#define BMA255_FIFO_FRAME_COUNT_MASK 0x3f
#define BMA255_FIFO_OVERRUN          0x80

// Data is only sampled at 125 Hz: the service subsamples it to every rate it offers, and the part
// draws about 100 uA there.
#define BMA255_DATA_ODR BMA255ODR_125HZ

static const int32_t s_freqs_mhz[] = {125000};

// Sampling interval of each output data rate
static const uint32_t s_odr_intervals_us[BMA255ODRCount] = {
  [BMA255ODR_1HZ] = BMA255SampleInterval_1HZ,     [BMA255ODR_10HZ] = BMA255SampleInterval_10HZ,
  [BMA255ODR_19HZ] = BMA255SampleInterval_19HZ,   [BMA255ODR_83HZ] = BMA255SampleInterval_83HZ,
  [BMA255ODR_125HZ] = BMA255SampleInterval_125HZ, [BMA255ODR_166HZ] = BMA255SampleInterval_166HZ,
  [BMA255ODR_250HZ] = BMA255SampleInterval_250HZ,
};

// The single instance, for interrupt and work contexts
static const struct pbl_bma255 *s_dev;

static BMA255PowerMode s_accel_power_mode = BMA255PowerMode_Normal;
static bool s_fifo_in_use;
static bool s_shake_detection_enabled;
static bool s_accel_outstanding_motion_work;
static bool s_accel_outstanding_data_work;
static bool s_fifo_overrun_detected;
//! Frames batched before a report through the FIFO, 0 for none.
static uint16_t s_num_frames;
//! Report latency asked for, in microseconds, or PBL_SENSOR_LATENCY_NONE.
static int32_t s_latency_us = PBL_SENSOR_LATENCY_NONE;
//! A FIFO drain stopped for lack of a buffer.
static bool s_drain_pending;
//! Sampling interval applied to the part, 0 before the first one.
static uint32_t s_interval_us;
//! Sampling interval measured from the time of the frames.
static struct pbl_sensor_rate s_rate;
//! Time of the last INT1 interrupt, in microseconds of uptime.
static uint64_t s_int1_time_us;
//! Slope threshold register value in use.
static uint8_t s_shake_threshold;
//! Operating modes that need the interrupt pins, a bit each.
static uint8_t s_interrupt_users;

// Each operating mode is enabled on its own; the part samples at the highest rate the enabled ones
// need.
typedef enum {
  AccelOperatingMode_Data,
  AccelOperatingMode_ShakeDetection,

  AccelOperatingModeCount,
} AccelOperatingMode;

static struct {
  bool enabled;
  BMA255ODR odr;
} s_operating_states[AccelOperatingModeCount] = {
  [AccelOperatingMode_Data] = {.odr = BMA255_DATA_ODR},
  [AccelOperatingMode_ShakeDetection] = {.odr = BMA255ODR_83HZ},
};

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

static int32_t prv_slope_threshold_mm_s2(uint8_t reg) {
  return (int32_t)((reg * BMA255_SLOPE_STEP_NUM + BMA255_SLOPE_STEP_DEN / 2) /
                   BMA255_SLOPE_STEP_DEN);
}

static uint8_t prv_slope_threshold_reg(int32_t mm_s2) {
  int64_t reg = (PBL_MAX(mm_s2, 0) * BMA255_SLOPE_STEP_DEN + BMA255_SLOPE_STEP_NUM / 2) /
                BMA255_SLOPE_STEP_NUM;

  return (uint8_t)PBL_MIN(reg, UINT8_MAX);
}

static bool prv_query_whoami(void) {
  const uint8_t chip_id = bma255_read_register(BMA255Register_BGW_CHIP_ID);
  PBL_LOG_DBG("Read BMA255 whoami byte 0x%" PRIx8 ", expecting 0x%" PRIx8, chip_id, BMA255_CHIP_ID);
  return (chip_id == BMA255_CHIP_ID);
}

//! Sampling interval the enabled operating modes need.
static uint32_t prv_get_sampling_interval(void) {
  BMA255ODR odr_max = BMA255ODR_1HZ;
  for (uint32_t i = 0; i < PBL_ARRAY_SIZE(s_operating_states); i++) {
    if (s_operating_states[i].enabled) {
      odr_max = PBL_MAX(odr_max, s_operating_states[i].odr);
    }
  }

  return s_odr_intervals_us[odr_max];
}

static BMA255ODR prv_get_odr(uint32_t interval_us) {
  for (uint32_t i = 0; i < PBL_ARRAY_SIZE(s_odr_intervals_us); i++) {
    if (s_odr_intervals_us[i] == interval_us) {
      return (BMA255ODR)i;
    }
  }

  PBL_ASSERTN(false);
  return BMA255ODR_1HZ;
}

/*
 * Power modes
 */

//! Set the LOW_POWER and LPW registers as required.
//! The LPW register is masked because it contains the sleep duration for our desired ODR.
static void prv_enter_power_mode(BMA255PowerMode mode) {
  bma255_write_register(BMA255Register_PMU_LOW_POWER,
                        s_power_mode[mode].low_power << BMA255_LOW_POWER_SHIFT);
  bma255_read_modify_write(BMA255Register_PMU_LPW, s_power_mode[mode].lpw << BMA255_LPW_POWER_SHIFT,
                           BMA255_LPW_POWER_MASK);

  // Workaround for error in transition to Suspend / Standby
  if (mode == BMA255PowerMode_Suspend || mode == BMA255PowerMode_Standby) {
    // Write to FIFO_CONFIG_1 to exit some unknown "intermittent state"
    // NOTE: This will clear the FIFO & FIFO status.
    bma255_read_modify_write(BMA255Register_FIFO_CONFIG_1, 0, 0);
  }
}

static void prv_set_accel_power_mode(BMA255PowerMode mode) {
  PBL_ASSERTN(mode == BMA255PowerMode_Normal || mode == BMA255PowerMode_LowPower1 ||
              mode == BMA255PowerMode_Standby);

  // Workaround for entering Normal Mode
  // LPM1 => Normal requires us to go through Suspend mode
  // LPM2 => Normal requires us to go through Standby mode
  if (mode == BMA255PowerMode_Normal) {
    if (s_accel_power_mode == BMA255PowerMode_LowPower1) {
      prv_enter_power_mode(BMA255PowerMode_Suspend);
    } else if (s_accel_power_mode == BMA255PowerMode_LowPower2) {
      prv_enter_power_mode(BMA255PowerMode_Standby);
    }
  }

  prv_enter_power_mode(mode);

  BMA255_DBG("BMA255: power level set to: 0x%x and 0x%x",
             bma255_read_register(BMA255Register_PMU_LPW),
             bma255_read_register(BMA255Register_PMU_LOW_POWER));

  s_accel_power_mode = mode;
}

/*
 * Data
 */

static void prv_report(uint8_t *buf, uint16_t num_frames, uint64_t timestamp_us) {
  // The low bits of each LSB byte are flags, not data
  for (uint32_t i = 0; i < (uint32_t)num_frames * BMA255_FRAME_SIZE; i += 2U) {
    buf[i] &= 0xf0;
  }

  const struct pbl_sensor_batch batch = {
    .data = buf,
    .chans = pbl_bma255_chans,
    .num_chans = PBL_ARRAY_SIZE(pbl_bma255_chans),
    .stride = BMA255_FRAME_SIZE,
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

  // The last frame is taken as sampled now
  const uint64_t now_us = pbl_uptime_us();
  const uint8_t fifo_status = bma255_read_register(BMA255Register_FIFO_STATUS);
  uint16_t frames = fifo_status & BMA255_FIFO_FRAME_COUNT_MASK;

  BMA255_DBG("Drain %" PRIu16 " frames", frames);

  if (frames > 0U) {
    (void)pbl_sensor_rate_update(&s_rate, now_us, frames);
  }

  while (frames > 0U) {
    uint16_t size;
    uint8_t *buf = pbl_sensor_buf_alloc(&s_dev->sensor, &size);

    if (buf == nullptr) {
      PBL_LOG_DBG("No free buffer, leaving samples in the FIFO");
      s_drain_pending = true;
      break;
    }

    uint16_t n = PBL_MIN(frames, size / BMA255_FRAME_SIZE);

    bma255_burst_read(BMA255Register_FIFO_DATA, buf, n * BMA255_FRAME_SIZE);
    frames -= n;
    prv_report(buf, n, now_us - (uint64_t)frames * s_rate.interval_us);
  }

  // Only a FIFO configuration write clears the overrun flag, and those need standby mode
  if ((fifo_status & BMA255_FIFO_OVERRUN) && !s_fifo_overrun_detected) {
    s_fifo_overrun_detected = true;
    PBL_LOG_WRN("bma255 fifo overrun detected: 0x%x!", fifo_status);
  }
}

static void prv_handle_data(void) {
  s_accel_outstanding_data_work = false;

  if (!s_fifo_in_use) {
    return;
  }

  // The watermark interrupt is not latched and the EXTI only sees rising edges: drain until it
  // clears, or no new edge comes and sampling stalls.
  for (int i = 0; i < 4 && !s_drain_pending; i++) {
    prv_drain_fifo();
    if (pbl_gpio_get(&s_dev->int2) <= 0) {
      break;
    }
  }
}

static void prv_handle_motion_interrupts(void) {
  s_accel_outstanding_motion_work = false;

  const uint8_t int0_status = bma255_read_register(BMA255Register_INT_STATUS_0);
  const uint8_t int2_status = bma255_read_register(BMA255Register_INT_STATUS_2);

  if ((int0_status & BMA255_INT_STATUS_0_SLOPE_MASK) == 0) {
    BMA255_DBG("No slope?: 0x%" PRIx8 " 0x%" PRIx8, int0_status, int2_status);
    return;
  }

  struct pbl_sensor_event event = {
    .type = PBL_SENSOR_EVENT_SHAKE,
    .timestamp_us = s_int1_time_us,
    .mod = PBL_SENSOR_MOD_X,
    .direction = ((int2_status & BMA255_INT_STATUS_2_SLOPE_SIGN) == 0) ? 1 : -1,
  };

  if (int2_status & BMA255_INT_STATUS_2_SLOPE_FIRST_Y) {
    event.mod = PBL_SENSOR_MOD_Y;
  } else if (int2_status & BMA255_INT_STATUS_2_SLOPE_FIRST_Z) {
    event.mod = PBL_SENSOR_MOD_Z;
  }

  pbl_sensor_report_event(&s_dev->sensor, &event);
}

// Services slope interrupts.
static void prv_bma255_IRQ1_handler(void) {
  BMA255_DBG("%s", "Slope Int");
  if (!s_accel_outstanding_motion_work) {
    s_accel_outstanding_motion_work = true;
    s_int1_time_us = pbl_uptime_us();
    prv_queue_work_from_isr(prv_handle_motion_interrupts);
  }
}

// Services FIFO interrupts.
// NOTE: The BMA255 Errata specifically states that we should keep the fifo /
//       data interrupt on INT2 to avoid "data inconsistencies" which arise when
//       we have it fifo / data interrupt on INT1.
static void prv_bma255_IRQ2_handler(void) {
  BMA255_DBG("%s", "Data Int");
  if (!s_accel_outstanding_data_work) {
    s_accel_outstanding_data_work = true;
    prv_queue_work_from_isr(prv_handle_data);
  }
}

static void prv_update_accel_interrupts(bool use, AccelOperatingMode mode) {
  const bool was_enabled = (s_interrupt_users != 0U);

  if (use) {
    s_interrupt_users |= (1U << mode);
  } else {
    s_interrupt_users &= ~(1U << mode);
  }

  const bool enable = (s_interrupt_users != 0U);
  if (enable == was_enabled) {
    return;
  }

  if (enable) {
    exti_enable(pbl_exti_stm32_config(&s_dev->int1));
    exti_enable(pbl_exti_stm32_config(&s_dev->int2));
  } else {
    exti_disable(pbl_exti_stm32_config(&s_dev->int1));
    exti_disable(pbl_exti_stm32_config(&s_dev->int2));
  }
}

/*
 * FIFO
 */

static void prv_program_fifo_register(uint8_t address, uint8_t data) {
  // To prevent lockups of the fifo, the fifo config registers should only be programmed
  // while in standby mode
  PBL_ASSERTN(s_accel_power_mode == BMA255PowerMode_Standby);
  const int retries = 2;
  uint8_t value;
  for (int i = 0; i <= retries; i++) {
    bma255_write_register(address, data);
    value = bma255_read_register(address);
    if (value == data) {
      return; // Write took, we are good
    }
    PBL_LOG_DBG("FIFO config write failed, initiating workaround ...");

    // FIXME: Sometimes writes to the FIFO registers fail. I am suspicious that the bma255 enters
    // suspend mode instead of standby mode. (The datasheet states that FIFO_CONFIG registers
    // accesses fail in suspend mode). It seems like the issue can be worked around by attempting
    // to enter standby mode again. Hopefully, bosch can illuminate for us what is going on here
    // but in the meantime let's use this workaround.
    prv_set_accel_power_mode(BMA255PowerMode_Normal);
    prv_set_accel_power_mode(BMA255PowerMode_Standby);
  }

  PBL_LOG_WRN("Failed to program fifo reg, 0x%" PRIx8 " = 0x%" PRIx8, address, data);
}

static void prv_set_fifo_mode(BMA255FifoMode mode) {
  BMA255_DBG("Set Fifo Mode: 0x%x", mode);
  const uint8_t out =
      (mode << BMA255_FIFO_MODE_SHIFT) | (BMA255FifoDataSel_XYZ << BMA255_FIFO_DATA_SEL_SHIFT);
  prv_program_fifo_register(BMA255Register_FIFO_CONFIG_1, out);
  // If the fifo had overflowed, the write above will have cleared the flag
  s_fifo_overrun_detected = false;
}

static void prv_configure_fifo_interrupts(bool enable) {
  BMA255_DBG("Enabling FIFO Interrupts: %d", (int)enable);

  bma255_write_register(BMA255Register_INT_MAP_1,
                        enable ? BMA255_INT_MAP_1_INT2_FIFO_WATERMARK : 0U);
  bma255_write_register(BMA255Register_INT_EN_1, enable ? BMA255_INT_EN_1_FIFO_WATERMARK : 0U);

  prv_update_accel_interrupts(enable, AccelOperatingMode_Data);
}

//! Batch @p num_frames in the FIFO before each report, or none.
static void prv_set_num_frames(uint16_t num_frames) {
  // Report what was queued under the previous setting first
  if (s_fifo_in_use) {
    prv_drain_fifo();
  }

  // Disable interrupts so they won't fire while we change the FIFO
  prv_configure_fifo_interrupts(false);

  // Workaround some bma255 issues:
  // Need to use Standby Mode to read/write the FIFO_CONFIG registers.
  prv_set_accel_power_mode(BMA255PowerMode_Normal); // Need to transition to Normal first
  prv_set_accel_power_mode(BMA255PowerMode_Standby);

  BMA255_DBG("Setting num frames to: %" PRIu16, num_frames);

  // Note that with the bma255, we do not want to use Bypass mode when
  // collecting a single sample as this will result in uneven sampling.
  // The accelerometer will wake up, provide several samples in quick
  // succession, and then go back to sleep for a period. Looking at the INT2
  // line shows similar to this:
  //           _   _   _                        _   _   _
  // .... ____| |_| |_| |______________________| |_| |_| |_________ .....
  //
  // By using a FIFO of depth 1, the bma255 respects EST mode and will provide
  // samples at a predictable interval and rate.
  const bool use_fifo = (num_frames > 0U);

  if (use_fifo) {
    PBL_LOG_DBG("Enabling FIFO");
    // Watermark is the number of samples to be collected
    prv_program_fifo_register(BMA255Register_FIFO_CONFIG_0, (uint8_t)num_frames);
    prv_set_fifo_mode(BMA255FifoMode_Fifo);
  } else {
    PBL_LOG_DBG("Disabling FIFO");
    prv_set_fifo_mode(BMA255FifoMode_Bypass);
  }

  prv_set_accel_power_mode(BMA255PowerMode_Normal);
  prv_set_accel_power_mode(BMA255PowerMode_LowPower1);

  s_num_frames = num_frames;
  s_fifo_in_use = use_fifo;
  s_drain_pending = false;

  prv_configure_fifo_interrupts(use_fifo);
}

//! Frames to batch for the report latency at the sampling interval in effect, 0 when not
//! sampling.
static uint16_t prv_latency_frames(void) {
  if (!s_operating_states[AccelOperatingMode_Data].enabled) {
    return 0U;
  }

  return pbl_sensor_latency_to_frames(s_latency_us, s_interval_us, BMA255_BATCH_MAX);
}

//! Apply the sampling interval the operating modes need, keeping the batching to the report
//! latency.
static void prv_configure_operating_mode(void) {
  const uint32_t interval_us = prv_get_sampling_interval();

  if (interval_us != s_interval_us) {
    // Report what was sampled at the old rate before changing it
    if (s_fifo_in_use) {
      prv_drain_fifo();
    }

    const BMA255ODR odr = prv_get_odr(interval_us);

    // Set the BW and TSleep to get the ODR we expect.
    bma255_write_register(BMA255Register_PMU_BW, s_odr_settings[odr].bw);
    bma255_read_modify_write(BMA255Register_PMU_LPW,
                             s_odr_settings[odr].tsleep << BMA255_LPW_SLEEP_DUR_SHIFT,
                             BMA255_LPW_SLEEP_DUR_MASK);

    PBL_LOG_DBG("Set sampling rate to %" PRIu32, (uint32_t)(1000000 / interval_us));

    s_interval_us = interval_us;
    pbl_sensor_rate_reset(&s_rate, interval_us);
  }

  if (s_accel_power_mode == BMA255PowerMode_Normal) {
    // This should only execute on startup or if the power mode
    // is left in normal power mode for some reason
    PBL_LOG_DBG("Enable low power mode");
    prv_set_accel_power_mode(BMA255PowerMode_LowPower1);
  }

  const uint16_t frames = prv_latency_frames();
  if (frames != s_num_frames) {
    prv_set_num_frames(frames);
  }
}

static void prv_set_operating_mode(AccelOperatingMode mode, bool enabled) {
  s_operating_states[mode].enabled = enabled;
  prv_configure_operating_mode();
}

/*
 * Shake detection
 */

static void prv_enable_shake_detection(void) {
  bma255_write_register(BMA255Register_INT_EN_0, BMA255_INT_EN_0_SLOPE_X_EN |
                                                     BMA255_INT_EN_0_SLOPE_Y_EN |
                                                     BMA255_INT_EN_0_SLOPE_Z_EN);

  bma255_write_register(BMA255Register_INT_MAP_0, BMA255_INT_MAP_0_INT1_SLOPE);

  // configure the anymotion interrupt to fire after 4 successive
  // samples are over the threhold specified
  bma255_write_register(BMA255Register_INT_6, s_shake_threshold);
  bma255_write_register(BMA255Register_INT_5,
                        BMA255_INT_5_SLOPE_DUR_MASK << BMA255_INT_5_SLOPE_DUR_SHIFT);

  prv_set_operating_mode(AccelOperatingMode_ShakeDetection, true);
}

static void prv_disable_shake_detection(void) {
  // Don't worry about the configuration registers but disable interrupts from the accel
  bma255_write_register(BMA255Register_INT_EN_0, 0);

  prv_set_operating_mode(AccelOperatingMode_ShakeDetection, false);
}

/*
 * Sensor operations
 */

static int prv_init(const struct pbl_sensor *sensor) {
  s_dev = PBL_CONTAINER_OF(sensor, const struct pbl_bma255, sensor);
  s_shake_threshold = s_dev->shake_threshold;

  bma255_gpio_init();
  pbl_gpio_configure(&s_dev->int1, PBL_GPIO_INPUT);
  pbl_gpio_configure(&s_dev->int2, PBL_GPIO_INPUT);

  if (!prv_query_whoami()) {
    PBL_LOG_ERR("Failed to query BMA255");
    return -ENODEV;
  }
  // Workaround to fix FIFO Frame Leakage: Disable temperature sensor (we're not using it anyways)
  // See Section 2.2.1 of
  // https://drive.google.com/a/pebble.com/file/d/0B9tTN3OlYns3bEZaczdoZUU3UEk/view
  bma255_write_register(BMA255Register_EXTENDED_MEMORY_MAP, BMA255_EXTENDED_MEMORY_MAP_OPEN);
  bma255_write_register(BMA255Register_EXTENDED_MEMORY_MAP, BMA255_EXTENDED_MEMORY_MAP_OPEN);
  bma255_write_register(BMA255Register_TEMPERATURE_SENSOR_CTRL, BMA255_TEMPERATURE_SENSOR_DISABLE);
  bma255_write_register(BMA255Register_EXTENDED_MEMORY_MAP, BMA255_EXTENDED_MEMORY_MAP_CLOSE);

  // The part keeps its registers across a reset of the MCU
  bma255_write_register(BMA255Register_PMU_RANGE, BMA255_PMU_RANGE_2G);

  exti_configure_pin(pbl_exti_stm32_config(&s_dev->int1), ExtiTrigger_Rising,
                     prv_bma255_IRQ1_handler);
  exti_configure_pin(pbl_exti_stm32_config(&s_dev->int2), ExtiTrigger_Rising,
                     prv_bma255_IRQ2_handler);

  pbl_sensor_rate_reset(&s_rate, s_odr_intervals_us[BMA255_DATA_ODR]);

  return 0;
}

static int prv_read(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                    struct pbl_sensor_frame *frame) {
  // The data registers do not take from the FIFO
  bma255_burst_read(BMA255Register_ACCD_X_LSB, frame->data, BMA255_FRAME_SIZE);
  for (uint32_t i = 0; i < BMA255_FRAME_SIZE; i += 2U) {
    frame->data[i] &= 0xf0;
  }
  frame->chans = pbl_bma255_chans;
  frame->num_chans = PBL_ARRAY_SIZE(pbl_bma255_chans);
  frame->timestamp_us = pbl_uptime_us();

  return 0;
}

static int32_t prv_applied_latency(void) {
  if (s_latency_us < 0 || !s_operating_states[AccelOperatingMode_Data].enabled) {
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
  switch (attr) {
    case PBL_SENSOR_ATTR_SAMPLING_FREQUENCY:
      if (*val < 0) {
        return -EINVAL;
      }
      if (*val == 0) {
        if (s_operating_states[AccelOperatingMode_Data].enabled) {
          prv_set_operating_mode(AccelOperatingMode_Data, false);
        }
        return 0;
      }
      // Any rate asked for runs at the data one
      prv_set_operating_mode(AccelOperatingMode_Data, true);
      *val = pbl_sensor_us_to_mhz(s_interval_us);
      return 0;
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
      *val = s_operating_states[AccelOperatingMode_Data].enabled
                 ? pbl_sensor_us_to_mhz(s_interval_us)
                 : 0;
      return 0;
    case PBL_SENSOR_ATTR_REPORT_LATENCY:
      *val = prv_applied_latency();
      return 0;
    case PBL_SENSOR_ATTR_BATCH_MAX:
      *val = BMA255_BATCH_MAX;
      return 0;
    case PBL_SENSOR_ATTR_RANGE:
      *val = (int32_t)(((int64_t)BMA255_RANGE_MG * 196133 + 10000) / 20000);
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
  if (type != PBL_SENSOR_EVENT_SHAKE) {
    return -ENOTSUP;
  }

  if (s_shake_detection_enabled == on) {
    return 0;
  }
  PBL_LOG_DBG("%s shake detection", on ? "Enabling" : "Disabling");

  prv_update_accel_interrupts(on, AccelOperatingMode_ShakeDetection);
  if (on) {
    prv_enable_shake_detection();
  } else {
    prv_disable_shake_detection();
  }

  s_shake_detection_enabled = on;

  return 0;
}

static int prv_event_attr_set(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                              enum pbl_sensor_event_attr attr, int32_t *val) {
  if (type != PBL_SENSOR_EVENT_SHAKE || attr != PBL_SENSOR_EVENT_ATTR_THRESHOLD) {
    return -ENOTSUP;
  }

  s_shake_threshold = prv_slope_threshold_reg(*val);
  bma255_write_register(BMA255Register_INT_6, s_shake_threshold);
  *val = prv_slope_threshold_mm_s2(s_shake_threshold);

  return 0;
}

static int prv_event_attr_get(const struct pbl_sensor *sensor, enum pbl_sensor_event_type type,
                              enum pbl_sensor_event_attr attr, int32_t *val) {
  if (type != PBL_SENSOR_EVENT_SHAKE || attr != PBL_SENSOR_EVENT_ATTR_THRESHOLD) {
    return -ENOTSUP;
  }

  *val = prv_slope_threshold_mm_s2(s_shake_threshold);

  return 0;
}

const struct pbl_sensor_ops pbl_bma255_ops = {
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
