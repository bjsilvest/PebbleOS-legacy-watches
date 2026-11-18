/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/audio.h>
#include <pbl/drivers/dma/stm32.h>
#include <pbl/drivers/gpio.h>

#include <pbl/soc/stm32/regs.h>

#define DFSDM_SAMPLE_RATE   16000U
#define DFSDM_BUFFER_LENGTH (256) // Each half fills 64 times per second

struct pbl_audio_stm32_dfsdm_state {
  int32_t in_buffer[2][DFSDM_BUFFER_LENGTH]; // 2k
  //! Frames of the current period written so far.
  size_t fill;
  uint32_t bytes_received;
  int samples_to_discard;
  int64_t hpf_y1; // Previous value of HPF output
  int16_t prev_r; // Previous random number generated for dithering
};

//! PDM microphone through the STM32F412 DFSDM.
struct pbl_audio_stm32_dfsdm {
  /** DAI. */
  struct pbl_audio_dai dai;
  struct pbl_audio_stm32_dfsdm_state *state;
  DFSDM_TypeDef *filter;
  DFSDM_Channel_TypeDef *channel;
  uint32_t regular_channel;
  uint32_t pdm_frequency;
  uint32_t rcc_apb_periph;
  const struct pbl_dma_stm32_stream *dma;
  struct pbl_gpio ck_gpio;
  struct pbl_gpio sd_gpio;
  uint8_t gpio_af;
  int power_on_delay_ms;
  int settling_delay_ms;
  //! Volume scalar (max 256)
  uint16_t volume;
  //! Final right shift after gain: a volume of 128 gives about half of full scale for normal
  //! speech.
  int final_right_shift;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_audio_dai_ops pbl_audio_stm32_dfsdm_ops;
/** @endcond */

#define PBL_AUDIO_STM32_DFSDM_DEFINE(sym, _name, ...)                                             \
  PBL_AUDIO_DAI_STATE_DEFINE(sym);                                                                \
  static struct pbl_audio_stm32_dfsdm_state sym##_dfsdm_state;                                    \
  PBL_DEVICE_INSTANCE(sym, struct pbl_audio_stm32_dfsdm, struct pbl_audio_dai, dai) {             \
    .dai = PBL_AUDIO_DAI_INIT(sym, _name, PBL_AUDIO_CAPTURE, &pbl_audio_stm32_dfsdm_ops, nullptr), \
    .state = &sym##_dfsdm_state, __VA_ARGS__                                                      \
  }
