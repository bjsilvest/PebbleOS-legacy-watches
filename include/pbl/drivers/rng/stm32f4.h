/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/rng/driver.h>

/**
 * @defgroup drivers_rng_stm32f4 STM32F4
 * @ingroup drivers_rng
 * @brief STM32F2 and STM32F4 @ref drivers_rng "RNG", clocked only while it generates a word.
 *
 * The driver defines the single instance.
 * @{
 */

/** @brief The random number generator. */
extern const struct pbl_rng pbl_rng_stm32f4;

/** @} */
