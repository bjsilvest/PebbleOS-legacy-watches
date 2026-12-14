/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/watchdog.h>
#include <pbl/kernel/init.h>
#include <pbl/soc/stm32/regs.h>

void pbl_soc_early_init(void) {
  SystemInit();

  // Already running if the stock bootloader started us: feed it until its device is up.
  (void)pbl_watchdog_feed(WATCHDOG);
}
