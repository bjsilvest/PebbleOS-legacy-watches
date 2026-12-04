/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! System clock source on the STM32F4 RTC, clocked by the 32.768 kHz LSE: the calendar and its
//! sub-second counter, which keep counting in STOP mode, unlike SysTick and the timers.
//!
//! The asynchronous prescaler is set to give PBL_TICK_HZ sub-second steps, the synchronous one
//! to keep the calendar at 1 Hz, so the stock bootloader and PRF still read the time. The
//! counter is the calendar time in sub-second steps, cut to 32 bits; setting the calendar moves
//! an offset instead, so the counter never jumps (see stm32_rtc_calendar_set()).

#include <stdint.h>

#include <pbl/drivers/rtc/stm32.h>
#include <pbl/drivers/timer.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/types.h>

#include <pbl/soc/stm32/regs.h>

#define LSE_HZ 32768U

static_assert(LSE_HZ % PBL_TICK_HZ == 0U, "the tick rate must divide the LSE");

#define PREDIV_A ((LSE_HZ / PBL_TICK_HZ) - 1U)
#define PREDIV_S (PBL_TICK_HZ - 1U)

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
  // Reading SSR freezes TR and DR until DR is read, so the three agree.
  const uint32_t ssr = STM32_RTC_REGS->SSR;
  const uint32_t tr = STM32_RTC_REGS->TR;
  const uint32_t dr = STM32_RTC_REGS->DR;
  const uint64_t seconds = (uint64_t)prv_days(dr) * 86400U + prv_seconds(tr);
  const uint32_t sub = (ssr <= PREDIV_S) ? (PREDIV_S - ssr) : 0U;

  return (uint32_t)(seconds * PBL_TICK_HZ) + sub;
}

#endif

void stm32_rtc_counter_moved(uint32_t before, uint32_t after) {
  s_offset += before - after;
}

static uint32_t prv_read(const struct pbl_clocksource *cs) {
  return stm32_rtc_counter_raw() + s_offset;
}

static int prv_init(const struct pbl_device *dev);

static const struct pbl_clocksource_ops s_ops = {
  .read = prv_read,
};

PBL_DEVICE_STATE_DEFINE(s_rtc_cs);
static const struct pbl_clocksource s_rtc_cs =
    PBL_CLOCKSOURCE_INIT(s_rtc_cs, "rtc", prv_init, &s_ops, 32);

const struct pbl_clocksource *const pbl_system_clocksource = &s_rtc_cs;

static int prv_init(const struct pbl_device *dev) {
  stm32_rtc_start();
  pbl_clocksource_set_hz(&s_rtc_cs, PBL_TICK_HZ);

  return 0;
}
