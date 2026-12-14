/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! PDM microphone through an STM32F4 SPI in I2S master receive mode, as the stock snowy firmware
//! did it: 2.048 MHz PDM clock, OpenPDMFilter decimation by 64 to 16 kHz, mono. The mic is
//! powered from the PMIC's LDO3.

#include <errno.h>

#include <pbl/drivers/audio/stm32/i2s_pdm_definitions.h>
#include <pbl/drivers/gpio/stm32f4.h>
#include <pbl/soc/stm32/sleep.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

//! About 100 ms for the filter to settle.
#define MS_TO_SETTLE 100U

static const struct pbl_audio_stm32_i2s_pdm *prv_dev(const struct pbl_audio_dai *dai) {
  return PBL_CONTAINER_OF(dai, const struct pbl_audio_stm32_i2s_pdm, dai);
}

static void prv_enable_gpio(const struct pbl_audio_stm32_i2s_pdm *mic) {
  pbl_gpio_stm32f4_af(&mic->ck_gpio, mic->gpio_af, 0, GPIO_High_Speed);
  pbl_gpio_stm32f4_af(&mic->sd_gpio, mic->gpio_af, 0, GPIO_High_Speed);
}

static void prv_disable_gpio(const struct pbl_audio_stm32_i2s_pdm *mic) {
  // Clock held low, data floating in analog mode, for the lowest power.
  pbl_gpio_configure(&mic->ck_gpio, PBL_GPIO_OUTPUT_LOW);
  pbl_gpio_stm32f4_analog(&mic->sd_gpio);
}

static void prv_i2s_configure(const struct pbl_audio_stm32_i2s_pdm *mic) {
  SPI_I2S_DeInit(mic->spi);
  I2S_InitTypeDef i2s;
  I2S_StructInit(&i2s);
  i2s.I2S_AudioFreq = I2S_AudioFreq_32k;
  i2s.I2S_Standard = I2S_Standard_LSB;
  i2s.I2S_DataFormat = I2S_DataFormat_16b;
  i2s.I2S_CPOL = I2S_CPOL_High;
  i2s.I2S_Mode = I2S_Mode_MasterRx;
  i2s.I2S_MCLKOutput = I2S_MCLKOutput_Disable;
  I2S_Init(mic->spi, &i2s);

  // The vendored I2S_Init() combines the HAL's packet length (16 bits, doubled for the LSB
  // standard) with the StdPeriph divisor of 32 * packetlength, so here it computes a prescaler of
  // 0 and falls back to 2: a ~9.6 MHz PDM clock instead of ~1 MHz, and a filter ISR that never
  // lets go of the CPU. Set the prescaler for 32 bit clocks per 32 kHz frame from the PLLI2S
  // output.
  const uint32_t pll_in = ((RCC->PLLCFGR & RCC_PLLCFGR_PLLSRC) ? HSE_VALUE : HSI_VALUE) /
                          (RCC->PLLCFGR & RCC_PLLCFGR_PLLM);
  const uint32_t plln = (RCC->PLLI2SCFGR & RCC_PLLI2SCFGR_PLLI2SN) >> 6;
  const uint32_t pllr = (RCC->PLLI2SCFGR & RCC_PLLI2SCFGR_PLLI2SR) >> 28;
  const uint32_t bit_clock = 32 * I2S_AudioFreq_32k;
  const uint32_t div = ((pll_in * plln) / pllr + bit_clock / 2) / bit_clock;
  mic->spi->I2SPR = (uint16_t)((div / 2) | ((div & 1) << 8));
}

static void prv_dma_handler(void *context, bool is_complete) {
  const struct pbl_audio_stm32_i2s_pdm *mic = context;
  struct pbl_audio_stm32_i2s_pdm_state *state = mic->state;
  const struct pbl_audio *card = pbl_audio_dai_card(&mic->dai);
  const struct pbl_audio_stream *stream = pbl_audio_stream(card, PBL_AUDIO_CAPTURE);
  uint16_t *pdm_buffer = state->in_buffer[is_complete ? 1 : 0];

  // The filter takes the bytes the other way round.
  for (size_t i = 0; i < I2S_PDM_BUFFER_LENGTH; i++) {
    pdm_buffer[i] = __REV16(pdm_buffer[i]);
  }

  const uint16_t *pdm_end = pdm_buffer + I2S_PDM_BUFFER_LENGTH;
  for (; pdm_buffer < pdm_end; pdm_buffer += I2S_PDM_DECIMATION) {
    uint16_t pcm[I2S_PDM_SAMPLE_RATE / 1000U]; // 1 ms
    Open_PDM_Filter_64((uint8_t *)pdm_buffer, pcm, mic->volume, &state->pdm_filter);
    if (state->discarded_ms < MS_TO_SETTLE) {
      state->discarded_ms++;
      continue;
    }

    for (size_t i = 0; i < PBL_ARRAY_SIZE(pcm); i++) {
      int16_t *period = pbl_audio_period(card, PBL_AUDIO_CAPTURE, state->idx);
      period[state->fill++] = (int16_t)pcm[i];
      if (state->fill == stream->period_frames) {
        state->fill = 0U;
        state->idx = (state->idx + 1U) % stream->periods;
        pbl_audio_period_elapsed(card, PBL_AUDIO_CAPTURE);
      }
    }
  }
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
  // The filter gain is fixed at the stock value
  caps->gain_min_mdb = 0;
  caps->gain_max_mdb = 0;
  caps->gain_step_mdb = 0;
  caps->gain_default_mdb = 0;
}

static int prv_start(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                     const struct pbl_audio_stream *stream, int32_t gain_mdb, bool mute) {
  const struct pbl_audio_stm32_i2s_pdm *mic = prv_dev(dai);
  struct pbl_audio_stm32_i2s_pdm_state *state = mic->state;

  if (dir != PBL_AUDIO_CAPTURE || stream->rate != I2S_PDM_SAMPLE_RATE || stream->channels != 1U) {
    return -EINVAL;
  }

  if (mic->supply != nullptr) {
    int ret = pbl_regulator_enable(mic->supply);

    if (ret != 0) {
      return ret;
    }
  }

  state->fill = 0U;
  state->idx = 0U;
  state->discarded_ms = 0U;
  state->pdm_filter = (TPDMFilter_InitStruct){
    .Fs = I2S_PDM_SAMPLE_RATE,
    .LP_HZ = 8000,
    .HP_HZ = 10,
    .Out_MicChannels = 1,
    .In_MicChannels = 1,
    .Decimation = I2S_PDM_DECIMATION,
    .MaxVolume = 64,
  };
  Open_PDM_Filter_Init(&state->pdm_filter);

  // The I2S, its PLL and the DMA stop in STOP mode.
  soc_stm32_stop_block();

  RCC_PLLI2SCmd(ENABLE);
  while (RCC_GetFlagStatus(RCC_FLAG_PLLI2SRDY) == RESET) {
  }

  prv_enable_gpio(mic);
  RCC_APB1PeriphClockCmd(mic->spi_rcc, ENABLE);
  prv_i2s_configure(mic);
  SPI_I2S_DMACmd(mic->spi, SPI_I2S_DMAReq_Rx, ENABLE);
  I2S_Cmd(mic->spi, ENABLE);

  pbl_dma_stm32_start_circular_u16(mic->dma, &mic->spi->DR, state->in_buffer,
                                   sizeof(state->in_buffer), DMA_Priority_High, prv_dma_handler,
                                   (void *)mic);

  return 0;
}

static int prv_stop(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir) {
  const struct pbl_audio_stm32_i2s_pdm *mic = prv_dev(dai);

  pbl_dma_stm32_stop(mic->dma);
  I2S_Cmd(mic->spi, DISABLE);
  RCC_APB1PeriphClockCmd(mic->spi_rcc, DISABLE);
  RCC_PLLI2SCmd(DISABLE);
  prv_disable_gpio(mic);
  if (mic->supply != nullptr) {
    (void)pbl_regulator_disable(mic->supply);
  }
  soc_stm32_stop_release();

  return 0;
}

const struct pbl_audio_dai_ops pbl_audio_stm32_i2s_pdm_ops = {
  .init = prv_init,
  .get_caps = prv_get_caps,
  .start = prv_start,
  .stop = prv_stop,
};
