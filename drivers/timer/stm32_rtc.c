/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! System clock source on the STM32F4 RTC, clocked by the 32.768 kHz LSE: the calendar and its
//! sub-second counter, which keep counting in STOP mode, unlike SysTick and the timers.
//!
//! The prescalers are the stock ones (see STM32_RTC_PREDIV_A), so the counter runs at
//! STM32_RTC_COUNTER_HZ (256 Hz), and the kernel converts to its ticks. The counter is the
//! calendar time in sub-second steps, cut to 32 bits; setting the calendar moves an offset
//! instead, so the counter never jumps (see stm32_rtc_calendar_set()).

#include <stdint.h>

#include <pbl/drivers/rtc/stm32f4.h>
#include <pbl/drivers/timer/stm32_rtc.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/types.h>
#include <pbl/soc/stm32/regs.h>

#define PREDIV_S STM32_RTC_PREDIV_S

static uint32_t s_offset;

#ifndef CONFIG_RTC_STM32F2
// The F2 has no sub-second register: its fast-mode calendar counts ticks (rtc/stm32f2.c).

static uint32_t prv_bcd(uint32_t v) {
  return ((v >> 4) * 10U) + (v & 0xfU);
}

// Days since 1970-01-01, after Howard Hinnant's days_from_civil().
static uint32_t prv_days(uint32_t dr) {
  int32_t y = 2000 + (int32_t)prv_bcd((dr & (RTC_DR_YT | RTC_DR_YU)) >> 16);
  const int32_t m = (int32_t)prv_bcd((dr & (RTC_DR_MT | RTC_DR_MU)) >> 8);
  const int32_t d = (int32_t)prv_bcd(dr & (RTC_DR_DT | RTC_DR_DU));

  y -= (m <= 2) ? 1 : 0;
  const int32_t era = y / 400;
  const int32_t yoe = y - era * 400;
  const int32_t doy = (153 * (m + ((m > 2) ? -3 : 9)) + 2) / 5 + d - 1;
  const int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

  return (uint32_t)(era * 146097 + doe - 719468);
}

static uint32_t prv_seconds(uint32_t tr) {
  const uint32_t h = prv_bcd((tr & (RTC_TR_HT | RTC_TR_HU)) >> 16);
  const uint32_t m = prv_bcd((tr & (RTC_TR_MNT | RTC_TR_MNU)) >> 8);
  const uint32_t s = prv_bcd(tr & (RTC_TR_ST | RTC_TR_SU));

  return (h * 60U + m) * 60U + s;
}

uint32_t stm32_rtc_counter_raw(void) {
  uint32_t ssr;
  uint32_t tr;
  uint32_t dr;
  uint32_t ssr_again;

  // Reading SSR should freeze TR and DR until DR is read, but not when the read meets a shadow
  // register update (STM32F4 erratum): read again until SSR did not change. The second SSR read
  // locks TR and DR too: read DR to release them, or the next read gets a stale TR.
  do {
    ssr = STM32_RTC_REGS->SSR;
    tr = STM32_RTC_REGS->TR;
    dr = STM32_RTC_REGS->DR;
    ssr_again = STM32_RTC_REGS->SSR;
    (void)STM32_RTC_REGS->DR;
  } while (ssr_again != ssr);

  const uint64_t seconds = (uint64_t)prv_days(dr) * 86400U + prv_seconds(tr);
  const uint32_t sub = (ssr <= PREDIV_S) ? (PREDIV_S - ssr) : 0U;

  return (uint32_t)(seconds * STM32_RTC_COUNTER_HZ) + sub;
}

#endif

void stm32_rtc_counter_moved(uint32_t before, uint32_t after) {
  s_offset += before - after;
}

static uint32_t prv_read(const struct pbl_clocksource *cs) {
  static uint32_t s_last;
  static bool s_have_last;
  const uint32_t now = stm32_rtc_counter_raw() + s_offset;

  // The kernel takes a step back for a near full wrap, 48 days ahead: never go back.
  if (s_have_last && (int32_t)(now - s_last) < 0) {
    return s_last;
  }
  s_last = now;
  s_have_last = true;
  return now;
}

static int prv_init(const struct pbl_device *dev);

static const struct pbl_clocksource_ops s_ops = {
  .read = prv_read,
};

PBL_DEVICE_STATE_DEFINE(pbl_timer_stm32_rtc_cs);
const struct pbl_clocksource pbl_timer_stm32_rtc_cs =
    PBL_CLOCKSOURCE_INIT(pbl_timer_stm32_rtc_cs, "rtc", prv_init, nullptr, &s_ops, 32);
PBL_DEVICE_REGISTER(pbl_timer_stm32_rtc_cs, &pbl_timer_stm32_rtc_cs.dev);

static int prv_init(const struct pbl_device *dev) {
  stm32_rtc_start();
  pbl_clocksource_set_hz(&pbl_timer_stm32_rtc_cs, STM32_RTC_COUNTER_HZ);

  return 0;
}
