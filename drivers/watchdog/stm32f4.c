/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! STM32F4 independent watchdog (IWDG). The stock bootloader starts it
//! before jumping to the firmware, and it cannot be stopped once running.

#include <stdbool.h>

#include <pbl/drivers/watchdog/driver.h>
#include <pbl/drivers/watchdog/stm32f4.h>
#include <pbl/soc/stm32/regs.h>

// LSI ~32 kHz / 64 = 500 Hz: the timeout in counts.
#define IWDG_PRESCALER IWDG_Prescaler_64
#define IWDG_RELOAD    ((CONFIG_WATCHDOG_TIMEOUT_MS / 2) - 1)

static_assert(IWDG_RELOAD <= 0xfff, "Watchdog timeout over the IWDG range");

static int prv_feed(const struct pbl_watchdog *wdt) {
  IWDG_ReloadCounter();

  return 0;
}

static int prv_init(const struct pbl_watchdog *wdt) {
  IWDG_WriteAccessCmd(IWDG_WriteAccess_Enable);
  IWDG_SetPrescaler(IWDG_PRESCALER);
  IWDG_SetReload(IWDG_RELOAD);
  IWDG_WriteAccessCmd(IWDG_WriteAccess_Disable);

  // Freeze the watchdog while a debugger halts the core.
  DBGMCU_APB1PeriphConfig(DBGMCU_IWDG_STOP, ENABLE);

  IWDG_Enable();

  return prv_feed(wdt);
}

// The bootloader may have started it: feeding one that is not running does no harm.
static bool prv_is_running(const struct pbl_watchdog *wdt) {
  return true;
}

static const struct pbl_watchdog_ops s_ops = {
  .init = prv_init,
  .feed = prv_feed,
  .is_running = prv_is_running,
};

PBL_WATCHDOG_STATE_DEFINE(pbl_watchdog_stm32f4);
const struct pbl_watchdog pbl_watchdog_stm32f4 =
    PBL_WATCHDOG_INIT(pbl_watchdog_stm32f4, "watchdog", nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_watchdog_stm32f4, &pbl_watchdog_stm32f4.dev);
