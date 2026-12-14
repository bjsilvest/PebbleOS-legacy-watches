/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/timer/driver.h>

/**
 * @defgroup drivers_timer_stm32_rtc STM32F2/F4 RTC timer
 * @ingroup drivers_timer
 * @brief Clock source on the STM32F2/F4 RTC calendar, which counts in STOP mode.
 * @{
 */

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_clocksource pbl_timer_stm32_rtc_cs;
/** @endcond */

/** @brief The RTC clock source. */
#define STM32_RTC_CLOCKSOURCE (&pbl_timer_stm32_rtc_cs)

/** @} */
