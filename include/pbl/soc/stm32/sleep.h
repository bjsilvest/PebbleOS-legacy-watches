/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Keep the SoC out of STOP mode, e.g. while a peripheral needs its
 * clock. Calls nest; each block needs a matching release.
 */
void soc_stm32_stop_block(void);

/** @brief Undo soc_stm32_stop_block(). */
void soc_stm32_stop_release(void);

/** @brief Whether nothing currently blocks STOP mode. */
bool soc_stm32_stop_is_allowed(void);

/** @brief How many times the SoC has entered STOP mode since boot. */
uint32_t soc_stm32_stop_entries(void);

/**
 * @brief Format and reset the time STOP mode was blocked, as
 * "site:ticks/periods" for each call site that started a blocked period.
 * Needs CONFIG_SOC_STM32_SLEEP_STATS.
 */
void soc_stm32_sleep_stats_take(char *buf, size_t len);
