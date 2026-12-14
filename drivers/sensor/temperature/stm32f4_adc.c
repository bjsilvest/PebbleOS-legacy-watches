/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! STM32F412 internal temperature sensor (datasheet section 6.3.21).

#include <errno.h>
#include <stdint.h>

#include <pbl/drivers/adc/stm32.h>
#include <pbl/drivers/sensor/temperature/stm32f4_adc.h>
#include <pbl/kernel/time.h>
#include <pbl/soc/stm32/regs.h>
#include <pbl/util/byteorder.h>
#include <pbl/util/size.h>

#define MILLIVOLTS_REF   760   // V25
#define MILLIDEGREES_REF 25000 // at 25 C
// Avg slope 2.5 mV/C: millidegrees = mV * 2000 / 5
#define SLOPE_NUMERATOR   5
#define SLOPE_DENOMINATOR 2000

static const struct pbl_sensor_chan s_chans[] = {
  PBL_SENSOR_CHAN(PBL_SENSOR_TEMP, PBL_SENSOR_MOD_NONE, 0, PBL_SENSOR_FMT_S32_LE, 1, 1, -3, 0),
};

static int prv_read(const struct pbl_sensor *sensor, enum pbl_sensor_type type,
                    struct pbl_sensor_frame *frame) {
  uint32_t vref_total;
  uint32_t vmon_total;

  pbl_adc_stm32_read(ADC_Channel_TempSensor, nullptr, &vref_total, &vmon_total);
  if (vref_total == 0U) {
    return -EIO;
  }

  const int32_t millivolts = pbl_adc_stm32_to_mv(vref_total, vmon_total, 1, 1);
  const int32_t millicelsius =
      MILLIDEGREES_REF + ((millivolts - MILLIVOLTS_REF) * SLOPE_DENOMINATOR) / SLOPE_NUMERATOR;

  pbl_put_le32((uint32_t)millicelsius, frame->data);
  frame->chans = s_chans;
  frame->num_chans = PBL_ARRAY_SIZE(s_chans);
  frame->timestamp_us = pbl_uptime_us();

  return 0;
}

static const struct pbl_sensor_ops s_ops = {
  .read = prv_read,
};

PBL_SENSOR_STATE_DEFINE(pbl_temp_stm32f4_adc);
const struct pbl_sensor pbl_temp_stm32f4_adc = PBL_SENSOR_INIT(
    pbl_temp_stm32f4_adc, "temp", nullptr, &s_ops, s_chans, 0U, PBL_SENSOR_MOUNT_IDENTITY);
PBL_DEVICE_REGISTER(pbl_temp_stm32f4_adc, &pbl_temp_stm32f4_adc.dev);
