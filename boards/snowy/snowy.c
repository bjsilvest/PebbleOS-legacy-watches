/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/board.h>
#include <pbl/drivers/als/stm32_adc.h>
#include <pbl/drivers/audio/stm32/i2s_pdm_definitions.h>
#include <pbl/drivers/backlight/pwm.h>
#include <pbl/drivers/display/ice40lp.h>
#include <pbl/drivers/dma/stm32.h>
#include <pbl/drivers/flash/s29vs.h>
#include <pbl/drivers/i2c/stm32f4.h>
#include <pbl/drivers/input/stm32_keys.h>
#include <pbl/drivers/power/charger/max14690.h>
#include <pbl/drivers/pwm/stm32.h>
#include <pbl/drivers/sensor/imu/bmi160.h>
#include <pbl/drivers/sensor/magnetometer/mag3110.h>
#include <pbl/drivers/uart/stm32f4.h>
#include <pbl/drivers/vibe/pwm.h>
#include <pbl/kernel/irq.h>
#include <pbl/util/size.h>

// Debug UART
///////////////////////////////////////////////////////////////////////////////

static UARTDeviceState s_dbg_uart_state;
static UARTDevice DBG_UART_DEVICE = {
  .state = &s_dbg_uart_state,
  .periph = USART3,
  .rcc_apb_periph = RCC_APB1Periph_USART3,
  .tx = PBL_GPIO(STM32_GPIOC, 10, 0),
  .rx = PBL_GPIO(STM32_GPIOC, 11, 0),
  .af = GPIO_AF_USART3,
  .irqn = PBL_IRQN(USART3),
};
PBL_IRQ_CONNECT(USART3, 12, uart_irq_handler, &DBG_UART_DEVICE, 0);
PBL_UART_STM32F4_DEFINE(s_dbg_uart, "usart3", 115200, &DBG_UART_DEVICE);

#ifdef CONFIG_NIMBLE_HCI_UART_STM32
// Bluetooth HCI
///////////////////////////////////////////////////////////////////////////////

// Hardware flow control holds the controller off while a byte is unread, so
// RX can stay interrupt driven.
static UARTDeviceState s_bt_hci_uart_state;
static UARTDevice BT_HCI_UART_DEVICE = {
  .state = &s_bt_hci_uart_state,
  .periph = USART1,
  .rcc_apb_periph = RCC_APB2Periph_USART1,
  .apb2 = true,
  .tx = PBL_GPIO(STM32_GPIOA, 9, 0),
  .rx = PBL_GPIO(STM32_GPIOA, 10, 0),
  .cts = PBL_GPIO(STM32_GPIOA, 11, 0),
  .rts = PBL_GPIO(STM32_GPIOA, 12, 0),
  .af = GPIO_AF_USART1,
  .irqn = PBL_IRQN(USART1),
};
UARTDevice *const BT_HCI_USART = &BT_HCI_UART_DEVICE;
PBL_IRQ_CONNECT(USART1, 11, uart_irq_handler, BT_HCI_USART, 0);
#endif

// Flash: S29VS parallel NOR on the FMC
///////////////////////////////////////////////////////////////////////////////

PBL_FLASH_S29VS_DEFINE(s_flash, "flash");

// Display: SPI6_TX on DMA2 stream 5, channel 1
///////////////////////////////////////////////////////////////////////////////

static struct pbl_dma_stm32_state s_ice40lp_tx_dma_state;
const struct pbl_dma_stm32_stream ICE40LP_TX_DMA = {
  .state = &s_ice40lp_tx_dma_state,
  .stream = DMA2_Stream5,
  .channel = DMA_Channel_1,
  .rcc = RCC_AHB1Periph_DMA2,
  .it_ht = DMA_IT_HTIF5,
  .it_tc = DMA_IT_TCIF5,
  .irqn = PBL_IRQN(DMA2_Stream5),
};

#ifdef CONFIG_BOARD_SPALDING
extern const uint8_t g_display_round_mask[];
PBL_DISPLAY_ICE40LP_DEFINE(s_display, "display", CONFIG_PLATFORM_DISPLAY_WIDTH,
                           CONFIG_PLATFORM_DISPLAY_HEIGHT, .round_mask = g_display_round_mask);
#else
PBL_DISPLAY_ICE40LP_DEFINE(s_display, "display", CONFIG_PLATFORM_DISPLAY_WIDTH,
                           CONFIG_PLATFORM_DISPLAY_HEIGHT);
#endif
// Same priority as the EXTI handlers, so the DMA handler cannot preempt the
// BUSY one.
PBL_IRQ_CONNECT(DMA2_Stream5, 13, pbl_dma_stm32_irq_handler, &ICE40LP_TX_DMA, 0);

// I2C1: PMIC and compass
///////////////////////////////////////////////////////////////////////////////

PBL_I2C_STM32F4_DEFINE(s_i2c1, "i2c1", I2C1, RCC_APB1Periph_I2C1, 400000,
                       PBL_GPIO(STM32_GPIOB, 6, 0), GPIO_AF_I2C1, PBL_GPIO(STM32_GPIOB, 9, 0),
                       GPIO_AF_I2C1);
PBL_IRQ_CONNECT(I2C1_EV, 11, pbl_i2c_stm32f4_ev_irq_handler, &s_i2c1, 0);
PBL_IRQ_CONNECT(I2C1_ER, 11, pbl_i2c_stm32f4_er_irq_handler, &s_i2c1, 0);

// Buttons: active low with pull-ups; Back has an external one
///////////////////////////////////////////////////////////////////////////////

PBL_STM32_KEYS_DEFINE(
    BUTTONS, "buttons",
    PBL_INPUT_GPIO_KEYS_KEY("Back", PBL_GPIO(STM32_GPIOG, 4, PBL_GPIO_ACTIVE_LOW),
                            PBL_INPUT_KEY_BACK, 40, false),
    PBL_INPUT_GPIO_KEYS_KEY("Up", PBL_GPIO(STM32_GPIOG, 3, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
                            PBL_INPUT_KEY_UP, 40, false),
    PBL_INPUT_GPIO_KEYS_KEY("Select",
                            PBL_GPIO(STM32_GPIOG, 1, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
                            PBL_INPUT_KEY_SELECT, 40, false),
    PBL_INPUT_GPIO_KEYS_KEY("Down",
                            PBL_GPIO(STM32_GPIOG, 2, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
                            PBL_INPUT_KEY_DOWN, 40, false));

// Compass: MAG3110, data ready active high on PF14
#ifdef CONFIG_BOARD_SPALDING
#define MAG3110_MOUNT PBL_SENSOR_MOUNT_MATRIX(1, 0, 0, 0, -1, 0, 0, 0, 1)
#else
#define MAG3110_MOUNT PBL_SENSOR_MOUNT_MATRIX(0, -1, 0, -1, 0, 0, 0, 0, 1)
#endif
PBL_SENSOR_MAG3110_DEFINE(s_mag3110, &s_i2c1.bus, 0x0e, MAG3110_MOUNT,
                          .int_gpio = PBL_GPIO(STM32_GPIOF, 14, 0));

// PMIC
///////////////////////////////////////////////////////////////////////////////

// MON output on ADC channel 1 (PA1)
PBL_CHARGER_MAX14690_DEFINE(s_max14690, &s_i2c1.bus, 0x28, .int_gpio = PBL_GPIO(STM32_GPIOG, 7, 0),
                            .mon_adc_channel = ADC_Channel_1,
                            .mon_adc_pin = PBL_GPIO(STM32_GPIOA, 1, 0));

// LDO3 (1.8 V): microphone
PBL_REGULATOR_MAX14690_DEFINE(s_ldo3, "ldo3", s_max14690, PBL_MAX14690_LDO3);

// Backlight: TIM12 CH1
///////////////////////////////////////////////////////////////////////////////

PBL_PWM_STM32_DEFINE(s_tim12, "tim12", TIM12, RCC_APB1Periph_TIM12, false, GPIO_AF_TIM12,
                     PBL_GPIO(STM32_GPIOB, 14, 0));

PBL_BACKLIGHT_PWM_DEFINE(s_backlight, "backlight", {},
                         PBL_PWM(&s_tim12.ctrl, 0, PBL_PWM_HZ(256), 0));

// Vibe: H-bridge driven by TIM10 CH1, enabled by PF4
///////////////////////////////////////////////////////////////////////////////

PBL_PWM_STM32_DEFINE(s_tim10, "tim10", TIM10, RCC_APB2Periph_TIM10, true, GPIO_AF_TIM10,
                     PBL_GPIO(STM32_GPIOB, 8, 0));

PBL_VIBE_PWM_DEFINE(s_vibe, true, .pwm = PBL_PWM(&s_tim10.ctrl, 0, PBL_PWM_HZ(22000), 0),
                    .ctl = PBL_GPIO(STM32_GPIOF, 4, 0));

// Ambient light: phototransistor on ADC1 channel 2, powered by PA3
///////////////////////////////////////////////////////////////////////////////

#ifdef CONFIG_BOARD_SPALDING
// Light sensor readings (3 s after the backlight went off) on a Pebble Time
// Round in seven lighting conditions, against the middle of each condition's
// usual lux range: the phototransistor jumps from the dark floor in the
// faintest light, then rises slowly up to sunlight.
static const struct pbl_als_lux_point s_als_lux_table[] = {
  {236, 0},      // closet, near pitch dark
  {2861, 2},     // dark room, light from a doorway
  {2995, 10},    // dim room, one small lamp
  {3589, 175},   // normal indoor light
  {3636, 550},   // bright room, desk lamp
  {3822, 3000},  // outdoors in shade
  {4006, 10000}, // direct sunlight
};
#else
// Light sensor readings (3 s after the backlight went off) on a Pebble Time
// in eight lighting conditions, against the middle of each condition's usual
// lux range: the phototransistor rises steeply up to room light, then
// flattens out. Not measured on a Steel.
static const struct pbl_als_lux_point s_als_lux_table[] = {
  {201, 0},      // closet, near pitch dark
  {216, 2},      // dark room, light from a doorway
  {403, 10},     // dim room, one small lamp
  {1600, 45},    // evening living room
  {2603, 175},   // normal indoor light
  {2854, 550},   // bright room, desk lamp
  {2957, 3000},  // outdoors in shade
  {3030, 10000}, // direct sunlight
};
#endif

static const struct pbl_als_scale s_als_scale = {
  .table = s_als_lux_table,
  .table_len = PBL_ARRAY_SIZE(s_als_lux_table),
};

PBL_ALS_STM32_ADC_DEFINE(s_als, &s_als_scale, .enable = PBL_GPIO(STM32_GPIOA, 3, 0),
                         .channel = ADC_Channel_2, .pin = PBL_GPIO(STM32_GPIOA, 2, 0));

// Accelerometer: BMI160 on SPI1, INT1 on PG5 and INT2 on PG6
///////////////////////////////////////////////////////////////////////////////

#ifdef CONFIG_BOARD_SPALDING
#define BMI160_MOUNT PBL_SENSOR_MOUNT_MATRIX(1, 0, 0, 0, -1, 0, 0, 0, 1)
#else
#define BMI160_MOUNT PBL_SENSOR_MOUNT_MATRIX(0, 1, 0, 1, 0, 0, 0, 0, 1)
#endif
PBL_SENSOR_BMI160_DEFINE(s_bmi160, BMI160_MOUNT, .int1 = PBL_GPIO(STM32_GPIOG, 5, 0),
                         .int2 = PBL_GPIO(STM32_GPIOG, 6, 0), .shake_threshold = 0x64,
                         .double_tap_threshold = 12500);

// Microphone: I2S on SPI2
///////////////////////////////////////////////////////////////////////////////

// SPI2_RX: DMA1 stream 3, channel 0
static struct pbl_dma_stm32_state s_mic_dma_state;
static const struct pbl_dma_stm32_stream MIC_DMA = {
  .state = &s_mic_dma_state,
  .stream = DMA1_Stream3,
  .channel = DMA_Channel_0,
  .rcc = RCC_AHB1Periph_DMA1,
  .it_ht = DMA_IT_HTIF3,
  .it_tc = DMA_IT_TCIF3,
  .irqn = PBL_IRQN(DMA1_Stream3),
};
PBL_IRQ_CONNECT(DMA1_Stream3, 14, pbl_dma_stm32_irq_handler, &MIC_DMA, 0);

PBL_AUDIO_STM32_I2S_PDM_DEFINE(s_pdm, "i2s2", .spi = SPI2, .spi_rcc = RCC_APB1Periph_SPI2,
                               .dma = &MIC_DMA, .ck_gpio = PBL_GPIO(STM32_GPIOB, 10, 0),
                               .sd_gpio = PBL_GPIO(STM32_GPIOB, 15, 0), .gpio_af = GPIO_AF_SPI2,
                               .supply = &s_ldo3, .volume = 250);

PBL_AUDIO_CARD_DEFINE(s_mic, "mic", &s_pdm, nullptr, nullptr, 0, 0);

void board_early_init(void) {
}

void board_init(void) {
}
