/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/watchdog/driver.h>

/**
 * @defgroup drivers_watchdog_stm32f4 STM32F4
 * @ingroup drivers_watchdog
 * @brief STM32F2 and STM32F4 independent @ref drivers_watchdog "watchdog", which cannot be
 * stopped once started. It is frozen while a debugger halts the core.
 *
 * The driver defines the single instance.
 * @{
 */

/** @brief The watchdog. */
extern const struct pbl_watchdog pbl_watchdog_stm32f4;

/** @} */
