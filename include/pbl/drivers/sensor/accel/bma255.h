/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/sensor/driver.h>

/**
 * @defgroup drivers_sensor_bma255 BMA255
 * @ingroup drivers_sensor
 * @brief Bosch BMA255 @ref drivers_sensor_driver "sensor", measuring acceleration.
 *
 * The part sits alone on silk's SPI3, which the driver drives itself. Frames are the raw words of
 * its data registers and FIFO, at its 2 g range; data comes through the FIFO at 125 Hz, on INT2.
 * It detects shakes, through its slope interrupt on INT1.
 *
 * @code{.c}
 * PBL_SENSOR_BMA255_DEFINE(s_bma255, PBL_SENSOR_MOUNT_MATRIX(-1, 0, 0, 0, -1, 0, 0, 0, -1),
 *                          .int1 = PBL_GPIO(STM32_GPIOA, 6, 0),
 *                          .int2 = PBL_GPIO(STM32_GPIOA, 3, 0), .shake_threshold = 64);
 * @endcode
 * @{
 */

/** @brief Most frames reported in a batch. */
#define BMA255_BATCH_MAX 32U

/** @brief Bytes of a frame: X, Y and Z. */
#define BMA255_FRAME_SIZE 6U

/** @brief BMA255. */
struct pbl_bma255 {
  /** Sensor. */
  struct pbl_sensor sensor;
  /** INT1 input: shakes. */
  struct pbl_gpio int1;
  /** INT2 input: data. */
  struct pbl_gpio int2;
  /** Slope threshold register value the shake threshold starts at, the stock one. */
  uint8_t shake_threshold;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_sensor_ops pbl_bma255_ops;
extern const struct pbl_sensor_chan pbl_bma255_chans[3];
/** @endcond */

/**
 * @brief Define a BMA255.
 *
 * Only one instance is supported.
 *
 * @param sym Symbol of the instance, a struct pbl_sensor.
 * @param _mount Mounting, from PBL_SENSOR_MOUNT_MATRIX().
 * @param ... Designated initializers of the struct pbl_bma255 fields.
 */
#define PBL_SENSOR_BMA255_DEFINE(sym, _mount, ...)                                       \
  PBL_SENSOR_STREAM_STATE_DEFINE(sym, 2, BMA255_BATCH_MAX *BMA255_FRAME_SIZE);           \
  PBL_DEVICE_INSTANCE(sym, struct pbl_bma255, struct pbl_sensor, sensor) {               \
    .sensor = PBL_SENSOR_INIT(sym, "bma255", nullptr, &pbl_bma255_ops, pbl_bma255_chans, \
                              PBL_BIT(PBL_SENSOR_EVENT_SHAKE), _mount),                  \
    __VA_ARGS__                                                                          \
  }

/** @} */
