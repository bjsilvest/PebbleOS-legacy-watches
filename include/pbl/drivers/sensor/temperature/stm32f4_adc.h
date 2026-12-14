/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/sensor/driver.h>

/**
 * @defgroup drivers_sensor_temp_stm32f4_adc STM32F4 ADC
 * @ingroup drivers_sensor
 * @brief STM32F4 die temperature sensor, read through ADC1.
 *
 * The driver defines the single instance.
 * @{
 */

/** @brief The die temperature sensor. */
extern const struct pbl_sensor pbl_temp_stm32f4_adc;

/** @} */
