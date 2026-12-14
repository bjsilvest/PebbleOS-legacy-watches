/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/audio/driver.h>
#include <pbl/drivers/dma/stm32.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/regulator.h>
#include <pbl/soc/stm32/regs.h>

#include <OpenPDMFilter.h>

#define I2S_PDM_SAMPLE_RATE 16000U
#define I2S_PDM_DECIMATION  (64)
#define I2S_PDM_BATCH_SIZE  (8)
//! Two 1K halves, each filling in about 1/64 s.
#define I2S_PDM_BUFFER_LENGTH (I2S_PDM_DECIMATION * I2S_PDM_BATCH_SIZE)

struct pbl_audio_stm32_i2s_pdm_state {
  uint16_t in_buffer[2][I2S_PDM_BUFFER_LENGTH]; // 2k
  TPDMFilter_InitStruct pdm_filter;
  //! Frames of the current period written so far.
  size_t fill;
  //! Period being written.
  uint8_t idx;
  //! Milliseconds of output discarded while the filter settles.
  uint8_t discarded_ms;
};

//! PDM microphone sampled by an SPI in I2S master receive mode, with the OpenPDMFilter decimating
//! to 16 kHz.
struct pbl_audio_stm32_i2s_pdm {
  /** DAI. */
  struct pbl_audio_dai dai;
  struct pbl_audio_stm32_i2s_pdm_state *state;
  SPI_TypeDef *spi;
  uint32_t spi_rcc; ///< RCC_APB1Periph_SPIx
  const struct pbl_dma_stm32_stream *dma;
  struct pbl_gpio ck_gpio;
  struct pbl_gpio sd_gpio;
  uint8_t gpio_af;
  //! Optional. Microphone supply, switched on while capturing.
  const struct pbl_regulator *supply;
  //! OpenPDMFilter gain (stock: 250)
  uint16_t volume;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_audio_dai_ops pbl_audio_stm32_i2s_pdm_ops;
/** @endcond */

#define PBL_AUDIO_STM32_I2S_PDM_DEFINE(sym, _name, ...)                                 \
  PBL_AUDIO_DAI_STATE_DEFINE(sym);                                                      \
  static struct pbl_audio_stm32_i2s_pdm_state sym##_pdm_state;                          \
  PBL_DEVICE_INSTANCE(sym, struct pbl_audio_stm32_i2s_pdm, struct pbl_audio_dai, dai) { \
    .dai = PBL_AUDIO_DAI_INIT(sym, _name, nullptr, &pbl_audio_stm32_i2s_pdm_ops),       \
    .state = &sym##_pdm_state, __VA_ARGS__                                              \
  }
