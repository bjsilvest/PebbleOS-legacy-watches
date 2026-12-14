/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! STM32F4 RTC, clocked by the 32.768 kHz LSE.
//!
//! The calendar holds UTC with a two-digit year (20xx), and the timezone lives in backup
//! registers, both as the stock firmware and PRF expect. The calendar is also the system clock
//! source (drivers/timer/stm32_rtc.c), and its wakeup timer ends STOP mode.

#include <errno.h>

#include <pbl/drivers/rtc/driver.h>
#include <pbl/drivers/rtc/stm32f4.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/types.h>
#include <pbl/soc/stm32/regs.h>
#include <pbl/system/rtc_registers.h>
#include <pbl/util/time.h>

#define LSE_HZ 32768U

//! How long to wait for the LSE to start. Empirically about 4 seconds.
#define LSE_READY_TIMEOUT_MS 5000

// EXTI line the RTC wakeup timer is wired to.
#define EXTI_LINE_RTC_WAKEUP (1U << 22)

// Wakeup counter clock, RTCCLK / 2: up to 4 s.
#define WAKEUP_HZ (LSE_HZ / 2U)

void stm32_rtc_wakeup_init(void) {
  RTC_ITConfig(RTC_IT_WUT, DISABLE);
  RTC_WakeUpCmd(DISABLE);
  RTC_WakeUpClockConfig(RTC_WakeUpClock_RTCCLK_Div2);

  EXTI->RTSR |= EXTI_LINE_RTC_WAKEUP;
  EXTI->FTSR &= ~EXTI_LINE_RTC_WAKEUP;
  EXTI->IMR |= EXTI_LINE_RTC_WAKEUP;
  pbl_irq_enable(PBL_IRQN(RTC_WKUP));
}

#ifndef CONFIG_RTC_STM32F2
// The F2 runs the calendar in fast mode instead: see stm32f2.c.

static void prv_lse_start(void) {
  // The LSE normally keeps running through standby to keep the RTC ticking;
  // it only stops if the MCU loses power completely.
  if (RCC->BDCR & RCC_BDCR_LSERDY) {
    return;
  }

  // Silk feeds the LSE from an external 32 kHz clock.
  RCC_LSEConfig(RCC_LSE_Bypass);
  for (int i = 0; i < LSE_READY_TIMEOUT_MS; ++i) {
    if (RCC->BDCR & RCC_BDCR_LSERDY) {
      return;
    }
    pbl_busy_wait_us(1000);
  }
}

void stm32_rtc_start(void) {
  static bool s_started;
  const uint32_t prediv_a = STM32_RTC_PREDIV_A;
  const uint32_t prediv_s = STM32_RTC_PREDIV_S;

  static_assert((STM32_RTC_PREDIV_A + 1U) * (STM32_RTC_PREDIV_S + 1U) == LSE_HZ, "1 Hz calendar");

  if (s_started) {
    return;
  }
  s_started = true;

  // Backup domain (RTC, backup registers) write access.
  RCC->APB1ENR |= RCC_APB1ENR_PWREN;
  PWR->CR |= PWR_CR_DBP;

  prv_lse_start();

  // The calendar keeps time across resets and is shared with the bootloader and PRF: only the
  // prescalers are set, to the stock ones, also over other prescalers an earlier build left.
  const bool running = (RCC->BDCR & RCC_BDCR_RTCEN) != 0U;
  if (!running) {
    RCC_RTCCLKConfig(RCC_RTCCLKSource_LSE);
    RCC_RTCCLKCmd(ENABLE);
  }
  if (!running || STM32_RTC_REGS->PRER != ((prediv_a << 16) | prediv_s)) {
    RTC_InitTypeDef init;
    RTC_StructInit(&init);
    init.RTC_AsynchPrediv = prediv_a;
    init.RTC_SynchPrediv = prediv_s;
    RTC_Init(&init);
  }

  RTC_WaitForSynchro();
  stm32_rtc_wakeup_init();
}

// Calendar
///////////////////////////////////////////////////////////////////////////////

static bool prv_sanitize(struct pbl_tm *t) {
  // The hardware only stores a two-digit year, so only 2000-2037 work (the upper bound is
  // time_t's 2038 limit). tm_year is years since 1900.
  if (t->tm_year < 100) {
    t->tm_year = 100;
    return true;
  } else if (t->tm_year > 137) {
    t->tm_year = 137;
    return true;
  }
  return false;
}

static void prv_calendar_write(time_t time) {
  struct pbl_tm t;
  pbl_gmtime_r(&time, &t);
  (void)prv_sanitize(&t);

  RTC_TimeTypeDef rtc_time = {
    .RTC_Hours = t.tm_hour,
    .RTC_Minutes = t.tm_min,
    .RTC_Seconds = t.tm_sec,
  };
  RTC_DateTypeDef rtc_date = {
    .RTC_WeekDay = t.tm_wday == 0 ? RTC_Weekday_Sunday : t.tm_wday,
    .RTC_Month = t.tm_mon + 1,
    .RTC_Date = t.tm_mday,
    .RTC_Year = t.tm_year % 100,
  };

  // The clock source counts the calendar: keep it continuous across the change.
  pbl_irq_lock();
  const uint32_t before = stm32_rtc_counter_raw();
  RTC_SetTime(RTC_Format_BIN, &rtc_time);
  RTC_SetDate(RTC_Format_BIN, &rtc_date);
  RTC_WaitForSynchro();
  stm32_rtc_counter_moved(before, stm32_rtc_counter_raw());
  pbl_irq_unlock();
}

static int prv_get_time(const struct pbl_rtc *rtc, time_t *out) {
  RTC_DateTypeDef rtc_date;
  RTC_TimeTypeDef rtc_time;
  RTC_TimeTypeDef rtc_time_before;
  int max_loops = 4;

  // Read the time on both sides of the date, and retry if a second (and so possibly the date)
  // rolled over in between.
  while (--max_loops) {
    RTC_GetTime(RTC_Format_BIN, &rtc_time_before);
    RTC_GetDate(RTC_Format_BIN, &rtc_date);
    RTC_GetTime(RTC_Format_BIN, &rtc_time);
    RTC_GetDate(RTC_Format_BIN, &rtc_date);
    if (rtc_time.RTC_Seconds == rtc_time_before.RTC_Seconds) {
      break;
    }
  }
  if (max_loops == 0) {
    return -EIO;
  }

  struct pbl_tm t = {
    .tm_sec = rtc_time.RTC_Seconds,
    .tm_min = rtc_time.RTC_Minutes,
    .tm_hour = rtc_time.RTC_Hours,
    .tm_mday = rtc_date.RTC_Date,
    .tm_mon = rtc_date.RTC_Month - 1,
    .tm_year = rtc_date.RTC_Year + 100,
  };

  // Guard against invalid values left behind by other firmware.
  const bool sanitized = prv_sanitize(&t);
  *out = pbl_mktime(&t);
  if (sanitized) {
    prv_calendar_write(*out);
  }

  return 0;
}

static int prv_set_time(const struct pbl_rtc *rtc, time_t t) {
  prv_calendar_write(t);
  return 0;
}

static int prv_init(const struct pbl_device *dev) {
  stm32_rtc_start();
  return 0;
}

static const struct pbl_rtc_ops s_ops = {
  .get_time = prv_get_time,
  .set_time = prv_set_time,
};

PBL_DEVICE_STATE_DEFINE(pbl_rtc_stm32f4);
const struct pbl_rtc pbl_rtc_stm32f4 =
    PBL_RTC_INIT(pbl_rtc_stm32f4, "rtc", prv_init, nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_rtc_stm32f4, &pbl_rtc_stm32f4.dev);

#endif

// Backup registers
///////////////////////////////////////////////////////////////////////////////

void retained_write(uint8_t id, uint32_t value) {
  RTC_WriteBackupRegister(id, value);
}

uint32_t retained_read(uint8_t id) {
  return RTC_ReadBackupRegister(id);
}

// Wakeup timer, to leave STOP mode
///////////////////////////////////////////////////////////////////////////////

static void prv_rtc_wkup_irq_handler(void) {
  if (RTC_GetITStatus(RTC_IT_WUT) != RESET) {
    RTC_WakeUpCmd(DISABLE);
    RTC_ClearITPendingBit(RTC_IT_WUT);
    EXTI->PR = EXTI_LINE_RTC_WAKEUP;
  }
}

PBL_IRQ_CONNECT(RTC_WKUP, 13, prv_rtc_wkup_irq_handler, , 0);

uint32_t stm32_rtc_wakeup_max_us(void) {
  return (uint32_t)((65536ULL * 1000000U) / WAKEUP_HZ);
}

void stm32_rtc_wakeup_set(uint32_t us) {
  uint32_t counter = (uint32_t)(((uint64_t)us * WAKEUP_HZ) / 1000000U);

  // RM0402: the first WUTF comes (WUT + 1) wakeup clock cycles after WUTE.
  counter = (counter > 0U) ? counter - 1U : 0U;
  if (counter > 0xffffU) {
    counter = 0xffffU;
  }

  RTC_ITConfig(RTC_IT_WUT, DISABLE);
  RTC_WakeUpCmd(DISABLE);
  RTC_SetWakeUpCounter(counter);
  RTC_ClearFlag(RTC_FLAG_WUTF);
  EXTI->PR = EXTI_LINE_RTC_WAKEUP;
  RTC_ClearITPendingBit(RTC_IT_WUT);
  RTC_WakeUpCmd(ENABLE);
  RTC_ITConfig(RTC_IT_WUT, ENABLE);
}

void stm32_rtc_wakeup_stop(void) {
  RTC_ITConfig(RTC_IT_WUT, DISABLE);
  RTC_WakeUpCmd(DISABLE);
  RTC_ClearFlag(RTC_FLAG_WUTF);
  EXTI->PR = EXTI_LINE_RTC_WAKEUP;
}

void stm32_rtc_resync(void) {
  // STOP freezes the shadow registers: wait for them to follow the counters again.
  STM32_RTC_REGS->ISR &= ~RTC_ISR_RSF;
  while ((STM32_RTC_REGS->ISR & RTC_ISR_RSF) == 0U) {
  }
}
