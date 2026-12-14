/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/sensor/driver.h>

/**
 * @defgroup drivers_sensor_bmi160 BMI160
 * @ingroup drivers_sensor
 * @brief Bosch BMI160 @ref drivers_sensor_driver "sensor", measuring acceleration: the gyroscope
 * stays suspended.
 *
 * The part sits alone on snowy's SPI1, which the driver drives itself. Frames are the raw words of
 * its data registers and FIFO, at its 4 g range. It detects shakes, through its any-motion
 * interrupt on INT1, and double taps; data comes on INT2.
 *
 * @code{.c}
 * PBL_SENSOR_BMI160_DEFINE(s_bmi160, PBL_SENSOR_MOUNT_MATRIX(0, 1, 0, 1, 0, 0, 0, 0, 1),
 *                          .int1 = PBL_GPIO(STM32_GPIOG, 5, 0),
 *                          .int2 = PBL_GPIO(STM32_GPIOG, 6, 0),
 *                          .shake_threshold = 0x64, .double_tap_threshold = 12500);
 * @endcode
 * @{
 */

/** @brief Most frames reported in a batch. */
#define BMI160_BATCH_MAX 32U

/** @brief Bytes of a frame: X, Y and Z. */
#define BMI160_FRAME_SIZE 6U

/** @brief BMI160. */
struct pbl_bmi160 {
  /** Sensor. */
  struct pbl_sensor sensor;
  /** INT1 input: shakes and double taps. */
  struct pbl_gpio int1;
  /** INT2 input: data. */
  struct pbl_gpio int2;
  /** Any-motion threshold register value the shake threshold starts at, the stock one. */
  uint8_t shake_threshold;
  /** Double tap threshold, in tenths of mg. */
  uint32_t double_tap_threshold;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_sensor_ops pbl_bmi160_ops;
extern const struct pbl_sensor_chan pbl_bmi160_chans[3];
/** @endcond */

/**
 * @brief Define a BMI160.
 *
 * Only one instance is supported.
 *
 * @param sym Symbol of the instance, a struct pbl_sensor.
 * @param _mount Mounting, from PBL_SENSOR_MOUNT_MATRIX().
 * @param ... Designated initializers of the struct pbl_bmi160 fields.
 */
#define PBL_SENSOR_BMI160_DEFINE(sym, _mount, ...)                                       \
  PBL_SENSOR_STREAM_STATE_DEFINE(sym, 2, BMI160_BATCH_MAX *BMI160_FRAME_SIZE);           \
  PBL_DEVICE_INSTANCE(sym, struct pbl_bmi160, struct pbl_sensor, sensor) {               \
    .sensor = PBL_SENSOR_INIT(                                                           \
        sym, "bmi160", nullptr, &pbl_bmi160_ops, pbl_bmi160_chans,                       \
        PBL_BIT(PBL_SENSOR_EVENT_SHAKE) | PBL_BIT(PBL_SENSOR_EVENT_DOUBLE_TAP), _mount), \
    __VA_ARGS__                                                                          \
  }

/** @} */
