/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! STM32F2 RTC (original Pebble), as the stock firmware drove it.
//!
//! The F2 calendar has no sub-second register, so the stock bootloader runs
//! it in "fast mode": with prescalers 7/3 the seconds count 1024 times a
//! second, and the time of day is a counter that wraps every 86400 ticks
//! (84 s). The wall clock is a time and counter value saved in backup
//! registers, which the bootloader and PRF read and write the same way.
//!
//! The counter, with its wraps added up, is also the system clock source
//! (drivers/timer/stm32_rtc.c), which reads it far more often than every
//! 84 s: STOP mode lasts 3.5 s at most. The wakeup timer, backup registers
//! and STOP resync are the F4 driver's (stm32.c).

#include <errno.h>

#include <pbl/drivers/rtc/driver.h>
#include <pbl/drivers/rtc/stm32f4.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/types.h>
#include <pbl/soc/stm32/regs.h>
#include <pbl/system/rtc_registers.h>

#include <pebble/services/time.h>

#define RTC_ASYNC_PRESCALER 7
#define RTC_SYNC_PRESCALER  3
//! Calendar "seconds" per real second in fast mode
#define HW_TICKS_HZ 1024U
static_assert(32768 / ((RTC_ASYNC_PRESCALER + 1) * (RTC_SYNC_PRESCALER + 1)) == HW_TICKS_HZ,
              "fast mode prescalers");
static_assert(HW_TICKS_HZ == STM32_RTC_COUNTER_HZ, "the clock source counts fast mode ticks");

//! The time of day counter wraps after a "day" of fast seconds.
#define TICKS_IN_AN_INTERVAL (60 * 60 * 24)
//! How often the wall clock is saved to the backup registers.
#define SAVE_TIME_FREQUENCY (30 * HW_TICKS_HZ)

typedef uint32_t RtcIntervalTicks;

//! Wall clock time at hardware tick s_time_tick_base.
static time_t s_time_base;
static int64_t s_time_tick_base;

//! Counter value at the last read, and the hardware ticks of the wraps seen.
static RtcIntervalTicks s_last_ticks;
static uint64_t s_coarse_ticks = 1;

static uint8_t prv_bcd_to_byte(uint32_t value) {
  return (uint8_t)(((value >> 4) * 10) + (value & 0x0f));
}

static RtcIntervalTicks prv_get_interval_ticks(void) {
  const uint32_t tr = STM32_RTC_REGS->TR;
  const uint8_t hours = prv_bcd_to_byte((tr & (RTC_TR_HT | RTC_TR_HU)) >> 16);
  const uint8_t minutes = prv_bcd_to_byte((tr & (RTC_TR_MNT | RTC_TR_MNU)) >> 8);
  const uint8_t seconds = prv_bcd_to_byte(tr & (RTC_TR_ST | RTC_TR_SU));
  return (((hours * 60) + minutes) * 60) + seconds;
}

static RtcIntervalTicks prv_elapsed_ticks(RtcIntervalTicks before, RtcIntervalTicks after) {
  return (after >= before) ? (after - before) : ((TICKS_IN_AN_INTERVAL - before) + after);
}

static time_t prv_ticks_to_time(uint64_t ticks) {
  return s_time_base + (time_t)(((int64_t)ticks - s_time_tick_base) / HW_TICKS_HZ);
}

static void prv_save_exact(RtcIntervalTicks interval_ticks, time_t time) {
  RTC_WriteBackupRegister(CURRENT_TIME_REGISTER, (uint32_t)time);
  RTC_WriteBackupRegister(CURRENT_INTERVAL_TICKS_REGISTER, interval_ticks);
}

static void prv_save(RtcIntervalTicks interval_ticks) {
  // Floored to the last whole second
  const RtcIntervalTicks at_second = (interval_ticks / HW_TICKS_HZ) * HW_TICKS_HZ;
  prv_save_exact(at_second, prv_ticks_to_time(s_coarse_ticks + interval_ticks));
}

//! Must run with interrupts off.
static uint64_t prv_get_hw_ticks(void) {
  const RtcIntervalTicks ticks = prv_get_interval_ticks();
  const RtcIntervalTicks last = s_last_ticks;
  s_last_ticks = ticks;

  bool save = false;
  if (ticks < last) {
    s_coarse_ticks += TICKS_IN_AN_INTERVAL;
    save = true;
  } else if (prv_elapsed_ticks(RTC_ReadBackupRegister(CURRENT_INTERVAL_TICKS_REGISTER), ticks) >
             SAVE_TIME_FREQUENCY) {
    // Saving often keeps a reset just before a wrap from looking fresh.
    save = true;
  }
  if (save) {
    prv_save(ticks);
  }

  return s_coarse_ticks + ticks;
}

static uint64_t prv_hw_ticks(void) {
  pbl_irq_lock();
  const uint64_t ticks = prv_get_hw_ticks();
  pbl_irq_unlock();
  return ticks;
}

void stm32_rtc_start(void) {
  static bool s_started;

  if (s_started) {
    return;
  }
  s_started = true;

  RCC->APB1ENR |= RCC_APB1ENR_PWREN;
  PWR->CR |= PWR_CR_DBP;

  // The stock bootloader starts the LSE and puts the RTC in fast mode on
  // every boot; only do it here if it did not.
  const uint32_t prer = STM32_RTC_REGS->PRER;
  if (!(RCC->BDCR & RCC_BDCR_RTCEN) || ((prer >> 16) & 0x7f) != RTC_ASYNC_PRESCALER ||
      (prer & 0x7fff) != RTC_SYNC_PRESCALER) {
    RCC_LSEConfig(RCC_LSE_ON);
    while (!(RCC->BDCR & RCC_BDCR_LSERDY)) {
    }
    RCC_RTCCLKConfig(RCC_RTCCLKSource_LSE);
    RCC_RTCCLKCmd(ENABLE);
    RTC_InitTypeDef init;
    RTC_StructInit(&init);
    init.RTC_AsynchPrediv = RTC_ASYNC_PRESCALER;
    init.RTC_SynchPrediv = RTC_SYNC_PRESCALER;
    RTC_Init(&init);
  }
  RTC_WaitForSynchro();

  // Recover the wall clock the bootloader or the last firmware saved.
  const RtcIntervalTicks saved_ticks = RTC_ReadBackupRegister(CURRENT_INTERVAL_TICKS_REGISTER);
  const time_t saved_time = (time_t)RTC_ReadBackupRegister(CURRENT_TIME_REGISTER);
  const RtcIntervalTicks before = prv_get_interval_ticks();
  s_time_base = saved_time + (time_t)(prv_elapsed_ticks(saved_ticks, before) / HW_TICKS_HZ);
  s_time_tick_base = -(int64_t)(before % HW_TICKS_HZ);

  // Restart the counter from zero, as the stock firmware did, so it does not
  // wrap early.
  RTC_TimeTypeDef rtc_time;
  RTC_TimeStructInit(&rtc_time);
  RTC_SetTime(RTC_Format_BIN, &rtc_time);
  s_last_ticks = 0;
  prv_save_exact(TICKS_IN_AN_INTERVAL - (HW_TICKS_HZ - (before % HW_TICKS_HZ)),
                 prv_ticks_to_time(s_coarse_ticks));

  stm32_rtc_wakeup_init();
}

uint32_t stm32_rtc_counter_raw(void) {
  return (uint32_t)prv_hw_ticks();
}

static int prv_get_time(const struct pbl_rtc *rtc, time_t *out) {
  (void)rtc;
  pbl_irq_lock();
  *out = prv_ticks_to_time(prv_get_hw_ticks());
  pbl_irq_unlock();
  return 0;
}

static int prv_set_time(const struct pbl_rtc *rtc, time_t time) {
  (void)rtc;
  // The calendar is not touched: the clock source keeps counting.
  pbl_irq_lock();
  s_time_base = time;
  s_time_tick_base = (int64_t)prv_get_hw_ticks();
  prv_save((RtcIntervalTicks)((uint64_t)s_time_tick_base - s_coarse_ticks));
  pbl_irq_unlock();
  return 0;
}

static int prv_init(const struct pbl_device *dev) {
  (void)dev;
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
