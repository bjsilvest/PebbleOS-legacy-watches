/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! PDM microphone through the STM32F412 DFSDM, as the stock silk firmware
//! did it: sinc filter, 10 Hz high-pass, volume, TPDF dither, 16 kHz mono.

#include <errno.h>

#include <pbl/drivers/audio/stm32/dfsdm_definitions.h>
#include <pbl/drivers/gpio/stm32f4.h>
#include <pbl/kernel/delay.h>
#include <pbl/soc/stm32/sleep.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

#define LFSR_SEED (0x3AEF)

#define DFSDM_DMA_PRIORITY DMA_Priority_VeryHigh

static void prv_dma_handler(void *context, bool is_complete);

static const struct pbl_audio_stm32_dfsdm *prv_dev(const struct pbl_audio_dai *dai) {
  return PBL_CONTAINER_OF(dai, const struct pbl_audio_stm32_dfsdm, dai);
}

static void prv_enable_gpio(const struct pbl_audio_stm32_dfsdm *this) {
  pbl_gpio_stm32f4_af(&this->ck_gpio, this->gpio_af, 0, GPIO_Medium_Speed);
  pbl_gpio_stm32f4_af(&this->sd_gpio, this->gpio_af, 0, GPIO_Medium_Speed);
}

static void prv_disable_gpio(const struct pbl_audio_stm32_dfsdm *this) {
  // Clock held low, data floating in analog mode, for the lowest power.
  pbl_gpio_configure(&this->ck_gpio, PBL_GPIO_OUTPUT_LOW);
  pbl_gpio_stm32f4_analog(&this->sd_gpio);
}

static void prv_dfsdm_configure(const struct pbl_audio_stm32_dfsdm *this) {
  const uint32_t k_max_sinc4_osr = 255;

  const uint32_t oversampling_ratio = this->pdm_frequency / DFSDM_SAMPLE_RATE;
  const uint32_t sinc_order =
      (oversampling_ratio <= k_max_sinc4_osr) ? DFSDM_SincOrder_Sinc4 : DFSDM_SincOrder_Sinc3;

  // Keep the filter output within 24 bits.
  int num_bits = ceil_log_two(oversampling_ratio);
  num_bits *= (sinc_order == DFSDM_SincOrder_Sinc4) ? 4 : 3;
  const uint32_t right_shift = PBL_MAX(num_bits - 24, 0);

  RCC_ClocksTypeDef clocks;
  RCC_GetClocksFreq(&clocks);
  const uint32_t prescaler = clocks.PCLK2_Frequency / this->pdm_frequency;

  DFSDM_Command(DISABLE);
  DFSDM_ChannelCmd(this->channel, DISABLE);
  DFSDM_FilterCmd(this->filter, DISABLE);

  DFSDM_TransceiverInitTypeDef transceiver;
  DFSDM_TransceiverStructInit(&transceiver);
  transceiver.DFSDM_Interface = DFSDM_Interface_SPI_RisingEdge;
  transceiver.DFSDM_Clock = DFSDM_Clock_Internal;
  transceiver.DFSDM_Input = DFSDM_Input_External;
  transceiver.DFSDM_Redirection = DFSDM_Redirection_Disabled;
  transceiver.DFSDM_PackingMode = DFSDM_PackingMode_Standard;
  transceiver.DFSDM_DataRightShift = right_shift;
  transceiver.DFSDM_Offset = 0;
  transceiver.DFSDM_CLKAbsenceDetector = DFSDM_CLKAbsenceDetector_Disable;
  transceiver.DFSDM_ShortCircuitDetector = DFSDM_ShortCircuitDetector_Enable;
  DFSDM_TransceiverInit(this->channel, &transceiver);

  DFSDM_FilterInitTypeDef filter;
  DFSDM_FilterStructInit(&filter);
  filter.DFSDM_SincOrder = sinc_order;
  filter.DFSDM_FilterOversamplingRatio = oversampling_ratio;
  filter.DFSDM_IntegratorOversamplingRatio = 1;
  DFSDM_FilterInit(this->filter, &filter);

  DFSDM_ConfigClkOutputSource(DFSDM_ClkOutSource_SysClock);
  DFSDM_ConfigClkOutputDivider(prescaler);
  DFSDM_SelectRegularChannel(this->filter, this->regular_channel);
  DFSDM_FastModeCmd(this->filter, ENABLE);
}

static int prv_init(const struct pbl_audio_dai *dai) {
  prv_disable_gpio(prv_dev(dai));
  return 0;
}

static void prv_get_caps(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                         struct pbl_audio_caps *caps) {
  if (dir != PBL_AUDIO_CAPTURE) {
    return;
  }

  caps->rates = PBL_AUDIO_RATE_16000;
  caps->min_channels = 1U;
  caps->max_channels = 1U;
  // The volume is fixed at the stock value
  caps->gain_min_mdb = 0;
  caps->gain_max_mdb = 0;
  caps->gain_step_mdb = 0;
  caps->gain_default_mdb = 0;
}

static int prv_start(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                     const struct pbl_audio_stream *stream, int32_t gain_mdb, bool mute) {
  const struct pbl_audio_stm32_dfsdm *this = prv_dev(dai);
  struct pbl_audio_stm32_dfsdm_state *state = this->state;

  if (dir != PBL_AUDIO_CAPTURE || stream->rate != DFSDM_SAMPLE_RATE || stream->channels != 1U) {
    return -EINVAL;
  }

  state->fill = 0U;
  state->idx = 0U;
  state->bytes_received = 0;
  state->samples_to_discard = (DFSDM_SAMPLE_RATE * this->settling_delay_ms) / 1000;
  state->hpf_y1 = 0;
  state->prev_r = LFSR_SEED;

  // The DFSDM and its DMA stop in STOP mode.
  soc_stm32_stop_block();

  prv_enable_gpio(this);
  RCC_APB2PeriphClockCmd(this->rcc_apb_periph, ENABLE);
  prv_dfsdm_configure(this);

  DFSDM_Command(ENABLE);
  DFSDM_ChannelCmd(this->channel, ENABLE);
  pbl_sleep_ms(this->power_on_delay_ms);

  DFSDM_DMATransferConfig(this->filter, DFSDM_DMAConversionMode_Regular, ENABLE);
  DFSDM_FilterCmd(this->filter, ENABLE);
  DFSDM_RegularContinuousModeCmd(this->filter, ENABLE);
  DFSDM_StartSoftwareRegularConversion(this->filter);

  pbl_dma_stm32_start_circular(this->dma, &this->filter->FLTRDATAR, state->in_buffer,
                               sizeof(state->in_buffer), DFSDM_DMA_PRIORITY, prv_dma_handler,
                               (void *)this);

  return 0;
}

static int prv_stop(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir) {
  const struct pbl_audio_stm32_dfsdm *this = prv_dev(dai);

  pbl_dma_stm32_stop(this->dma);
  DFSDM_ChannelCmd(this->channel, DISABLE);
  DFSDM_Command(DISABLE);
  RCC_APB2PeriphClockCmd(this->rcc_apb_periph, DISABLE);
  prv_disable_gpio(this);
  soc_stm32_stop_release();

  return 0;
}

//! Galois LFSR, for dither.
static int16_t prv_get_lfsr(int16_t prev) {
  uint16_t lfsr = (uint16_t)prev;
  lfsr = (lfsr >> 1) ^ (-(lfsr & 1) & 0xB400);
  return (int16_t)lfsr;
}

static void prv_dma_handler(void *context, bool is_complete) {
  const struct pbl_audio_stm32_dfsdm *this = context;
  struct pbl_audio_stm32_dfsdm_state *state = this->state;
  const struct pbl_audio *card = pbl_audio_dai_card(&this->dai);
  const struct pbl_audio_stream *stream = pbl_audio_stream(card, PBL_AUDIO_CAPTURE);
  const int32_t *dfsdm_buffer = state->in_buffer[is_complete ? 1 : 0];

  if (state->bytes_received == 0) {
    // Seed the high-pass filter to avoid a startup transient.
    state->hpf_y1 = dfsdm_buffer[0] >> 8;
  }
  state->bytes_received += DFSDM_BUFFER_LENGTH * sizeof(*dfsdm_buffer);

  for (int i = 0; i < DFSDM_BUFFER_LENGTH; i++) {
    // The 24-bit sample is in the top of the 32-bit register.
    int32_t sample = dfsdm_buffer[i] >> 8;

    // Single-pole high-pass filter at 10 Hz to remove DC:
    // y[n] = a0 * x[n] + b1 * y[n-1], output x[n] - y[n].
    const int64_t b1 = 32639; // exp(-2 * PI * 10 / 16000), scaled by 2^15
    const int64_t a0 = 129;   // 1 - b1, scaled by 2^15
    const int64_t y = a0 * (int64_t)sample + b1 * state->hpf_y1;
    state->hpf_y1 = y >> 15;
    sample -= state->hpf_y1;

    sample *= this->volume;

    // Triangular PDF dither, 2 LSBs relative to the output.
    const int16_t r = prv_get_lfsr(state->prev_r);
    int16_t tpdf = (r / 2) + (state->prev_r / 2);
    state->prev_r = r;
    tpdf >>= this->final_right_shift - 1;
    sample += tpdf;

    sample >>= this->final_right_shift;
    sample = __SSAT(sample, 16);

    if (state->samples_to_discard > 0) {
      state->samples_to_discard--;
      continue;
    }

    int16_t *period = pbl_audio_period(card, PBL_AUDIO_CAPTURE, state->idx);
    period[state->fill++] = (int16_t)sample;
    if (state->fill == stream->period_frames) {
      state->fill = 0U;
      state->idx = (state->idx + 1U) % stream->periods;
      pbl_audio_period_elapsed(card, PBL_AUDIO_CAPTURE);
    }
  }
}

const struct pbl_audio_dai_ops pbl_audio_stm32_dfsdm_ops = {
  .init = prv_init,
  .get_caps = prv_get_caps,
  .start = prv_start,
  .stop = prv_stop,
};
