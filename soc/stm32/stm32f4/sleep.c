/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/kernel/time.h>
#include <pbl/kernel/irq.h>
#include <pbl/soc/stm32/sleep.h>

#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

static int s_block_count;

#ifdef CONFIG_SOC_STM32_SLEEP_STATS
#include <stdio.h>

#include <pbl/drivers/rtc.h>
#include <pbl/util/math.h>

//! Time STOP was blocked, by the call site that started each blocked period.
//! The last slot takes the sites the others have no room for.
#define NUM_SITES 6U

static struct {
  uintptr_t addr;
  uint32_t ticks;
  uint32_t periods;
} s_sites[NUM_SITES];
static uint32_t s_holder;
static uint64_t s_period_start;

static void prv_period_begin(uintptr_t addr) {
  uint32_t i = 0U;
  while (i < NUM_SITES - 1U && s_sites[i].addr != addr && s_sites[i].addr != 0U) {
    i++;
  }
  if (i < NUM_SITES - 1U) {
    s_sites[i].addr = addr;
  }
  s_sites[i].periods++;
  s_holder = i;
  s_period_start = pbl_uptime_ticks();
}

static void prv_period_account(void) {
  const uint64_t now = pbl_uptime_ticks();
  s_sites[s_holder].ticks += (uint32_t)(now - s_period_start);
  s_period_start = now;
}

void soc_stm32_sleep_stats_take(char *buf, size_t len) {
  size_t used = 0U;
  buf[0] = '\0';

  pbl_irq_lock();
  if (s_block_count > 0) {
    prv_period_account();
  }
  for (uint32_t i = 0U; i < NUM_SITES && used < len; i++) {
    if (s_sites[i].periods == 0U && s_sites[i].ticks == 0U) {
      continue;
    }
    const int n = sniprintf(buf + used, len - used, "%lx:%lu/%lu ", (unsigned long)s_sites[i].addr,
                            (unsigned long)s_sites[i].ticks, (unsigned long)s_sites[i].periods);
    used += (size_t)MAX(n, 0);
    s_sites[i].ticks = 0U;
    s_sites[i].periods = 0U;
  }
  pbl_irq_unlock();
}
#endif

void soc_stm32_stop_block(void) {
  pbl_irq_lock();
#ifdef CONFIG_SOC_STM32_SLEEP_STATS
  if (s_block_count == 0) {
    prv_period_begin((uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1U);
  }
#endif
  ++s_block_count;
  pbl_irq_unlock();
}

void soc_stm32_stop_release(void) {
  pbl_irq_lock();
  PBL_ASSERTN(s_block_count > 0);
  --s_block_count;
#ifdef CONFIG_SOC_STM32_SLEEP_STATS
  if (s_block_count == 0) {
    prv_period_account();
  }
#endif
  pbl_irq_unlock();
}

bool soc_stm32_stop_is_allowed(void) {
  return s_block_count == 0;
}
