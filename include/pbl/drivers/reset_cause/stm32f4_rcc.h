/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/reset_cause/driver.h>

/**
 * @defgroup drivers_reset_cause_stm32f4_rcc STM32F4 RCC
 * @ingroup drivers_reset_cause
 * @brief @ref drivers_reset_cause "Reset causes" from the reset flags of the STM32F2 and STM32F4
 * RCC.
 *
 * The driver defines the single instance.
 * @{
 */

/** @brief The reset cause device. */
extern const struct pbl_reset_cause pbl_reset_cause_stm32f4_rcc;

/** @} */
