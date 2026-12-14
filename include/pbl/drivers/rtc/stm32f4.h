/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/rtc.h>

/** @brief The STM32F4 calendar RTC, or the STM32F2 one in fast mode. */
extern const struct pbl_rtc pbl_rtc_stm32f4;

#define STM32_RTC (&pbl_rtc_stm32f4)

/** @cond INTERNAL_HIDDEN */
// Shared with the clock source on the same RTC (drivers/timer/stm32_rtc.c).

//! Prescalers of the stock bootloader, firmware and PRF: a 1 Hz calendar in 256 sub-second
//! steps. The stock PRF takes its milliseconds from the sub-second counter and resets in a loop
//! with any other set-up, which the RTC keeps across resets.
#define STM32_RTC_PREDIV_A 127U
#define STM32_RTC_PREDIV_S 255U
#ifdef CONFIG_RTC_STM32F2
//! Rate of the clock source: the F2 fast-mode calendar "seconds" (rtc/stm32f2.c).
#define STM32_RTC_COUNTER_HZ 1024U
#else
//! Rate of the clock source: the sub-second steps.
#define STM32_RTC_COUNTER_HZ (STM32_RTC_PREDIV_S + 1U)
#endif

//! Start the LSE and the RTC, with the stock prescalers.
void stm32_rtc_start(void);

//! The calendar in sub-second steps, cut to 32 bits.
uint32_t stm32_rtc_counter_raw(void);

//! The calendar was set: keep the clock source where it was.
void stm32_rtc_counter_moved(uint32_t before, uint32_t after);

//! Route the wakeup timer to its EXTI line and interrupt.
void stm32_rtc_wakeup_init(void);
/** @endcond */

/** @brief Longest wakeup delay, in microseconds. */
uint32_t stm32_rtc_wakeup_max_us(void);

/** @brief Raise the RTC wakeup interrupt, which ends STOP mode, in @p us microseconds. */
void stm32_rtc_wakeup_set(uint32_t us);

/** @brief Cancel the wakeup. */
void stm32_rtc_wakeup_stop(void);

/** @brief After STOP mode, wait for the calendar registers to be readable again. */
void stm32_rtc_resync(void);
