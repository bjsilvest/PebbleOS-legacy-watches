/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>

#include <pbl/drivers/reset_cause/driver.h>
#include <pbl/drivers/reset_cause/stm32f4_rcc.h>
#include <pbl/soc/stm32/regs.h>

static int prv_read(const struct pbl_reset_cause *rc, pbl_reset_cause_t *causes) {
  const uint32_t csr = RCC->CSR;

  *causes = 0U;
  if ((csr & RCC_CSR_PORRSTF) != 0U) {
    *causes |= PBL_RESET_CAUSE_POWER_ON;
  }
  if ((csr & RCC_CSR_BORRSTF) != 0U) {
    *causes |= PBL_RESET_CAUSE_BROWN_OUT;
  }
  if ((csr & RCC_CSR_PADRSTF) != 0U) {
    *causes |= PBL_RESET_CAUSE_PIN;
  }
  if ((csr & RCC_CSR_SFTRSTF) != 0U) {
    *causes |= PBL_RESET_CAUSE_SOFTWARE;
  }
  if ((csr & (RCC_CSR_WDGRSTF | RCC_CSR_WWDGRSTF)) != 0U) {
    *causes |= PBL_RESET_CAUSE_WATCHDOG;
  }
  if ((csr & RCC_CSR_LPWRRSTF) != 0U) {
    *causes |= PBL_RESET_CAUSE_LOW_POWER;
  }

  return 0;
}

static int prv_clear(const struct pbl_reset_cause *rc) {
  RCC->CSR |= RCC_CSR_RMVF;

  return 0;
}

static const struct pbl_reset_cause_ops s_ops = {
  .read = prv_read,
  .clear = prv_clear,
};

PBL_RESET_CAUSE_STATE_DEFINE(pbl_reset_cause_stm32f4_rcc);
const struct pbl_reset_cause pbl_reset_cause_stm32f4_rcc =
    PBL_RESET_CAUSE_INIT(pbl_reset_cause_stm32f4_rcc, "reset_cause", nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_reset_cause_stm32f4_rcc, &pbl_reset_cause_stm32f4_rcc.dev);
