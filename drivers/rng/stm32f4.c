/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <stdint.h>

#include <pbl/drivers/rng/driver.h>
#include <pbl/drivers/rng/stm32f4.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/mutex.h>
#include <pbl/soc/stm32/regs.h>

// Give up on a peripheral that never becomes ready (e.g. not emulated).
#define MAX_POLLS 100000U

static PBL_MUTEX_DEFINE(s_rng_lock);

static int prv_read_word(const struct pbl_rng *rng, uint32_t *word) {
  bool success = false;
  // maximum number of seed errors we allow before giving up:
  uint8_t attempts_left = 3;
  uint8_t non_equal_count = 0;
  uint32_t previous_value = 0;
  uint32_t polls = 0;

  pbl_mutex_lock(&s_rng_lock, PBL_FOREVER);
  RCC->AHB2ENR |= RCC_AHB2ENR_RNGEN;
  STM32_RNG_REGS->CR |= RNG_CR_RNGEN;

  while (true) {
    while (attempts_left && polls++ < MAX_POLLS) {
      const uint32_t status = STM32_RNG_REGS->SR;

      // Clock errors would indicate a programming error (RNG clock not 48 MHz).
      PBL_ASSERTN((status & (RNG_SR_CECS | RNG_SR_CEIS)) == 0);

      if (status & (RNG_SR_SECS | RNG_SR_SEIS)) {
        // On a seed error ST recommends clearing SEI and restarting the RNG.
        STM32_RNG_REGS->SR &= ~RNG_SR_SEIS;
        STM32_RNG_REGS->CR &= ~RNG_CR_RNGEN;
        STM32_RNG_REGS->CR |= RNG_CR_RNGEN;
        non_equal_count = 0;
        previous_value = 0;
        --attempts_left;
        continue;
      }

      if (status & RNG_SR_DRDY) {
        break;
      }
    }

    if (!attempts_left || polls >= MAX_POLLS) {
      break;
    }

    // FIPS 140-2 continuous test: never use the first value after enabling,
    // and fail if two consecutive values are equal.
    *word = STM32_RNG_REGS->DR;
    if (*word != previous_value) {
      ++non_equal_count;
      if (non_equal_count >= 2) {
        success = true;
        break;
      }
    }
    previous_value = *word;
  }

  STM32_RNG_REGS->CR &= ~RNG_CR_RNGEN;
  RCC->AHB2ENR &= ~RCC_AHB2ENR_RNGEN;
  pbl_mutex_unlock(&s_rng_lock);

  return success ? 0 : -EIO;
}

static const struct pbl_rng_ops s_ops = {
  .read_word = prv_read_word,
};

PBL_RNG_STATE_DEFINE(pbl_rng_stm32f4);
const struct pbl_rng pbl_rng_stm32f4 = PBL_RNG_INIT(pbl_rng_stm32f4, "rng", nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_rng_stm32f4, &pbl_rng_stm32f4.dev);
