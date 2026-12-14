/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/regulator.h>
#include <pbl/drivers/sensor/driver.h>

/**
 * @defgroup drivers_sensor_mag3110 MAG3110
 * @ingroup drivers_sensor
 * @brief NXP MAG3110 @ref drivers_sensor_driver "sensor", measuring the magnetic field.
 *
 * It samples at 5 or 20 Hz, with an interrupt per frame; frames are the big-endian words of its
 * data registers.
 *
 * @code{.c}
 * PBL_SENSOR_MAG3110_DEFINE(s_mag3110, &s_i2c1.bus, 0x0e,
 *                           PBL_SENSOR_MOUNT_MATRIX(0, -1, 0, -1, 0, 0, 0, 0, 1),
 *                           .int_gpio = PBL_GPIO(STM32_GPIOF, 14, 0));
 * @endcode
 * @{
 */

/** @brief Bytes of a frame: X, Y and Z. */
#define MAG3110_FRAME_SIZE 6U

/** @brief MAG3110. */
struct pbl_mag3110 {
  /** Sensor, child of the I2C bus. */
  struct pbl_sensor sensor;
  /** I2C device. */
  struct pbl_i2c_dev i2c;
  /** Data ready interrupt, active high, on an EXTI line. */
  struct pbl_gpio int_gpio;
  /** Optional switched supply, on only while sampling. */
  const struct pbl_regulator *supply;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_sensor_ops pbl_mag3110_ops;
extern const struct pbl_sensor_chan pbl_mag3110_chans[3];
/** @endcond */

/**
 * @brief Define a MAG3110.
 *
 * Only one instance is supported.
 *
 * @param sym Symbol of the instance, a struct pbl_sensor.
 * @param _bus I2C bus.
 * @param _addr 7-bit I2C address.
 * @param _mount Mounting, from PBL_SENSOR_MOUNT_MATRIX().
 * @param ... Designated initializers of the remaining fields: @c int_gpio and @c supply.
 */
#define PBL_SENSOR_MAG3110_DEFINE(sym, _bus, _addr, _mount, ...)                                 \
  PBL_SENSOR_STREAM_STATE_DEFINE(sym, 2, MAG3110_FRAME_SIZE);                                    \
  PBL_DEVICE_INSTANCE(sym, struct pbl_mag3110, struct pbl_sensor, sensor) {                      \
    .sensor = PBL_SENSOR_INIT(sym, "mag3110", &(_bus)->dev, &pbl_mag3110_ops, pbl_mag3110_chans, \
                              0, _mount),                                                        \
    .i2c = PBL_I2C_DEV(_bus, _addr), __VA_ARGS__                                                 \
  }

/** @} */
