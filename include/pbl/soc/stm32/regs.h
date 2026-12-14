/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! The STM32F4 device and Standard Peripheral Library headers, for PebbleOS code.
//!
//! CMSIS names the RTC, internal flash and RNG register blocks RTC, FLASH and RNG, which are also
//! the roles of the board's RTC, external flash and RNG devices: here they are STM32_RTC_REGS,
//! STM32_FLASH_REGS and STM32_RNG_REGS.

#include <stm32f4xx.h>

#define STM32_RTC_REGS   ((RTC_TypeDef *)RTC_BASE)
#define STM32_FLASH_REGS ((FLASH_TypeDef *)FLASH_R_BASE)
#define STM32_RNG_REGS   ((RNG_TypeDef *)RNG_BASE)

#undef RTC
#undef FLASH
#undef RNG
