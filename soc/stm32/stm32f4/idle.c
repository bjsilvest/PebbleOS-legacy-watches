/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! Idle: WFI, or STOP mode (clocks off, low-power regulator) for longer gaps, woken by the RTC
//! wakeup timer or any EXTI line, as the stock firmware did. The system clock source is the RTC,
//! which keeps counting in STOP. SysTick, the clock event device, stops there and reaches only a
//! fraction of a second: the RTC wakeup timer wakes the CPU up for the next timeout instead.

#include <inttypes.h>

#include <pbl/analytics/analytics.h>
#include <pbl/bluetooth/hci_uart.h>
#include <pbl/drivers/flash.h>
#include <pbl/drivers/rtc/stm32f4.h>
#include <pbl/kernel/compiler.h>
#include <pbl/kernel/idle.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/soc/stm32/sleep.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#include <pbl/soc/stm32/regs.h>

//! Shortest STOP worth the PLL restart and RTC resynchronization after it.
#define MIN_STOP_US 5000U
//! Wake this early to be back on the PLL before the deadline.
#define EARLY_WAKEUP_US 2000U
//! Well below the ~8 s IWDG.
#define MAX_STOP_US 3500000U

// The kernel's, from kernel/kernel.h: ticks until the next timeout, PBL_TICK_FOREVER if none.
pbl_tick_t timeout_ticks_until_next(void);

enum {
  IDLE_WFI,
  IDLE_STOP,
};

//! STM32F2/F4 erratum: after waking from STOP or SLEEP the core can misbehave
//! depending on the bytes after "bx lr". Keep WFI 16-byte aligned and pad the
//! rest of the cache line with NOPs.
static PBL_NOINLINE PBL_NAKED void prv_do_wfi(void) {
  __asm volatile(
      ".align 4 \n"
      "wfi      \n"
      "nop      \n"
      "bx lr    \n"
      "nop      \n"
      "nop      \n"
      "nop      \n"
      "nop      \n"
      "nop      \n");
}

static volatile uint32_t s_stop_entries;

uint32_t soc_stm32_stop_entries(void) {
  return s_stop_entries;
}

static void prv_enter_stop(void *arg) {
  s_stop_entries++;

  RCC->APB1ENR |= RCC_APB1ENR_PWREN;

  // Low-power regulator in STOP (plus low voltage, on the F412), not standby.
  // On the F439 the same bit is LPUDS (under-drive), which stays clear.
  uint32_t cr = PWR->CR;
  cr &= ~PWR_CR_PDDS;
  // The internal flash powers down too, as the stock firmware had it.
  cr |= PWR_CR_LPDS | PWR_CR_FPDS;
#if defined(CONFIG_HAL_STM32_STM32F412)
  cr |= PWR_CR_LPLVDS;
#endif
  PWR->CR = cr;

  SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
  __DSB();
  prv_do_wfi();
  __ISB();
  SCB->SCR &= ~SCB_SCR_SLEEPDEEP_Msk;

  // STOP leaves us on the HSI: back to the PLL.
  RCC->CR |= RCC_CR_PLLON;
  while ((RCC->CR & RCC_CR_PLLRDY) == 0) {
  }
  RCC->CFGR = (RCC->CFGR & ~RCC_CFGR_SW) | RCC_CFGR_SW_PLL;
  while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL) {
  }
}

static void prv_wfi_enter(void) {
  prv_do_wfi();
}

static void prv_stop_enter(void) {
  const pbl_tick_t ticks = timeout_ticks_until_next();
  uint32_t us = (ticks == PBL_TICK_FOREVER)
                    ? MAX_STOP_US
                    : (uint32_t)MIN(((uint64_t)ticks * 1000000U) / PBL_TICK_HZ, MAX_STOP_US);

  if (us < MIN_STOP_US || !soc_stm32_stop_is_allowed()) {
    prv_do_wfi();
    return;
  }

  us = MIN(us - EARLY_WAKEUP_US, MIN(MAX_STOP_US, stm32_rtc_wakeup_max_us()));
  stm32_rtc_wakeup_set(us);
  pbl_flash_power_down(FLASH, prv_enter_stop, nullptr);
  stm32_rtc_wakeup_stop();
  stm32_rtc_resync();
}

const struct pbl_idle_state pbl_soc_idle_states[] = {
  [IDLE_WFI] = {.name = "wfi", .min_ticks = 1, .exit_ticks = 0, .enter = prv_wfi_enter},
  [IDLE_STOP] = {.name = "stop", .min_ticks = 6, .exit_ticks = 2, .enter = prv_stop_enter},
};
const size_t pbl_soc_num_idle_states = ARRAY_LENGTH(pbl_soc_idle_states);

int pbl_soc_idle_state_limit(void) {
  return soc_stm32_stop_is_allowed() ? IDLE_STOP : IDLE_WFI;
}

#ifdef CONFIG_SOC_STM32_SLEEP_STATS
static uint64_t s_last_us[3];

static void prv_collect_sleep_stats(void) {
  const uint64_t now[3] = {pbl_uptime_ms() * 1000U, pbl_idle_residency_us(IDLE_WFI),
                           pbl_idle_residency_us(IDLE_STOP)};
  const uint64_t total = now[0] - s_last_us[0];
  const uint64_t wfi = now[1] - s_last_us[1];
  const uint64_t stop = now[2] - s_last_us[2];

  for (size_t i = 0; i < ARRAY_LENGTH(now); i++) {
    s_last_us[i] = now[i];
  }
  if (total == 0U) {
    return;
  }

  // In 0.01 %, over the heartbeat period.
  static char s_buf[112];
  const uint64_t run = (total > wfi + stop) ? total - wfi - stop : 0U;
  PBL_LOG_ALWAYS("Sleep: run %lu wfi %lu stop %lu", (unsigned long)((run * 10000U) / total),
                 (unsigned long)((wfi * 10000U) / total),
                 (unsigned long)((stop * 10000U) / total));
  soc_stm32_sleep_stats_take(s_buf, sizeof(s_buf));
  PBL_LOG_ALWAYS("Sleep: blocked %s", s_buf);
#ifdef CONFIG_NIMBLE_HCI_UART_STM32
  pbl_bt_hci_uart_copy_rx_stats(s_buf, sizeof(s_buf));
  PBL_LOG_ALWAYS("Sleep: hci %s", s_buf);
#endif
}
PBL_ANALYTICS_COLLECTOR_DEFINE(prv_collect_sleep_stats);
#endif
