/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/sensor/driver.h>

/**
 * @defgroup drivers_sensor_lis3dh LIS3DH
 * @ingroup drivers_sensor
 * @brief ST LIS3DH @ref drivers_sensor_driver "sensor", measuring acceleration.
 *
 * Configured as the stock firmware of the original Pebble did: +/-4 g, high resolution. Frames
 * are the raw words of its data registers and FIFO; batches come from the FIFO watermark, single
 * frames from data ready, both on INT1. It detects shakes, as single clicks on any axis, on INT2.
 *
 * @code{.c}
 * PBL_SENSOR_LIS3DH_DEFINE(s_lis3dh, &s_i2c1.bus, 0x19,
 *                          PBL_SENSOR_MOUNT_MATRIX(0, -1, 0, 1, 0, 0, 0, 0, -1),
 *                          .int1 = PBL_GPIO(STM32_GPIOC, 8, 0),
 *                          .int2 = PBL_GPIO(STM32_GPIOC, 9, 0), .shake_threshold = 0x7f);
 * @endcode
 * @{
 */

/** @brief Most frames reported in a batch: the FIFO depth. */
#define LIS3DH_BATCH_MAX 32U

/** @brief Bytes of a frame: X, Y and Z. */
#define LIS3DH_FRAME_SIZE 6U

/** @brief Frames a buffer holds: a full FIFO takes both, more wait in the FIFO. */
#define LIS3DH_BUF_FRAMES 16U

/** @brief LIS3DH. */
struct pbl_lis3dh {
  /** Sensor, child of the I2C bus. */
  struct pbl_sensor sensor;
  /** I2C device. */
  struct pbl_i2c_dev i2c;
  /** INT1 input, active high: data. */
  struct pbl_gpio int1;
  /** INT2 input, active high: shakes. */
  struct pbl_gpio int2;
  /** Click threshold register value the shake threshold starts at. */
  uint8_t shake_threshold;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_sensor_ops pbl_lis3dh_ops;
extern const struct pbl_sensor_chan pbl_lis3dh_chans[3];
/** @endcond */

/**
 * @brief Define a LIS3DH.
 *
 * Only one instance is supported.
 *
 * @param sym Symbol of the instance, a struct pbl_sensor.
 * @param _bus I2C bus.
 * @param _addr 7-bit I2C address.
 * @param _mount Mounting, from PBL_SENSOR_MOUNT_MATRIX().
 * @param ... Designated initializers of the remaining fields: @c int1, @c int2 and
 *            @c shake_threshold.
 */
#define PBL_SENSOR_LIS3DH_DEFINE(sym, _bus, _addr, _mount, ...)                               \
  PBL_SENSOR_STREAM_STATE_DEFINE(sym, 2, LIS3DH_BUF_FRAMES *LIS3DH_FRAME_SIZE);               \
  PBL_DEVICE_INSTANCE(sym, struct pbl_lis3dh, struct pbl_sensor, sensor) {                    \
    .sensor = PBL_SENSOR_INIT(sym, "lis3dh", &(_bus)->dev, &pbl_lis3dh_ops, pbl_lis3dh_chans, \
                              PBL_BIT(PBL_SENSOR_EVENT_SHAKE), _mount),                       \
    .i2c = PBL_I2C_DEV(_bus, _addr), __VA_ARGS__                                              \
  }

/** @} */
