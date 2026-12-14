/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/board.h>
#include <pbl/board/partitions.h>
#include <pbl/drivers/als/stm32_adc.h>
#include <pbl/drivers/audio/stm32/dfsdm_definitions.h>
#include <pbl/drivers/backlight/pwm.h>
#include <pbl/drivers/display/sharp_ls013b7dh01_stm32.h>
#include <pbl/drivers/dma/stm32.h>
#include <pbl/drivers/flash/mx25u.h>
#include <pbl/drivers/i2c/stm32f4.h>
#include <pbl/drivers/input/stm32_keys.h>
#include <pbl/drivers/power/charger/as3701b.h>
#include <pbl/drivers/pwm/stm32.h>
#include <pbl/drivers/regulator/gpio.h>
#include <pbl/drivers/sensor/accel/bma255.h>
#include <pbl/drivers/uart/stm32f4.h>
#include <pbl/drivers/vibe/pwm.h>
#include <pbl/kernel/irq.h>
#include <pbl/util/size.h>

// Debug UART
///////////////////////////////////////////////////////////////////////////////

static UARTDeviceState s_dbg_uart_state;
static UARTDevice DBG_UART_DEVICE = {
  .state = &s_dbg_uart_state,
  .periph = USART1,
  .rcc_apb_periph = RCC_APB2Periph_USART1,
  .apb2 = true,
  .tx = PBL_GPIO(STM32_GPIOA, 9, 0),
  .rx = PBL_GPIO(STM32_GPIOB, 7, 0),
  .af = GPIO_AF_USART1,
  .irqn = PBL_IRQN(USART1),
};
PBL_IRQ_CONNECT(USART1, 12, uart_irq_handler, &DBG_UART_DEVICE, 0);
PBL_UART_STM32F4_DEFINE(s_dbg_uart, "usart1", 115200, &DBG_UART_DEVICE);

#ifdef CONFIG_NIMBLE_HCI_UART_STM32
// Bluetooth HCI
///////////////////////////////////////////////////////////////////////////////

// USART6_RX: DMA2 stream 1, channel 5. The H4 UART has no flow control, so
// RX must not depend on interrupt latency.
static struct pbl_dma_stm32_state s_bt_hci_rx_dma_state;
static const struct pbl_dma_stm32_stream BT_HCI_RX_DMA = {
  .state = &s_bt_hci_rx_dma_state,
  .stream = DMA2_Stream1,
  .channel = DMA_Channel_5,
  .rcc = RCC_AHB1Periph_DMA2,
  .it_ht = DMA_IT_HTIF1,
  .it_tc = DMA_IT_TCIF1,
  .irqn = PBL_IRQN(DMA2_Stream1),
};
PBL_IRQ_CONNECT(DMA2_Stream1, 11, pbl_dma_stm32_irq_handler, &BT_HCI_RX_DMA, 0);

static UARTDeviceState s_bt_hci_rx_uart_state;
static UARTDevice BT_HCI_RX_UART_DEVICE = {
  .state = &s_bt_hci_rx_uart_state,
  .periph = USART6,
  .rcc_apb_periph = RCC_APB2Periph_USART6,
  .apb2 = true,
  .rx = PBL_GPIO(STM32_GPIOA, 12, 0),
  .af = GPIO_AF_USART6,
  .irqn = PBL_IRQN(USART6),
  .rx_dma = &BT_HCI_RX_DMA,
};
UARTDevice *const BT_HCI_USART = &BT_HCI_RX_UART_DEVICE;
PBL_IRQ_CONNECT(USART6, 11, uart_irq_handler, BT_HCI_USART, 0);

static UARTDeviceState s_bt_hci_tx_uart_state;
static UARTDevice BT_HCI_TX_UART_DEVICE = {
  .state = &s_bt_hci_tx_uart_state,
  .periph = USART2,
  .rcc_apb_periph = RCC_APB1Periph_USART2,
  .tx = PBL_GPIO(STM32_GPIOA, 2, 0),
  .af = GPIO_AF_USART2,
  .irqn = PBL_IRQN(USART2),
};
UARTDevice *const BT_HCI_TX_UART = &BT_HCI_TX_UART_DEVICE;
PBL_IRQ_CONNECT(USART2, 11, uart_irq_handler, BT_HCI_TX_UART, 0);
#endif

// Buttons: active high; Back has an external pull-down, the others use the internal one
///////////////////////////////////////////////////////////////////////////////

PBL_STM32_KEYS_DEFINE(BUTTONS, "buttons",
                      PBL_INPUT_GPIO_KEYS_KEY("Back", PBL_GPIO(STM32_GPIOC, 13, 0),
                                              PBL_INPUT_KEY_BACK, 40, false),
                      PBL_INPUT_GPIO_KEYS_KEY("Up", PBL_GPIO(STM32_GPIOD, 2, PBL_GPIO_PULL_DOWN),
                                              PBL_INPUT_KEY_UP, 40, false),
                      PBL_INPUT_GPIO_KEYS_KEY("Select",
                                              PBL_GPIO(STM32_GPIOH, 0, PBL_GPIO_PULL_DOWN),
                                              PBL_INPUT_KEY_SELECT, 40, false),
                      PBL_INPUT_GPIO_KEYS_KEY("Down", PBL_GPIO(STM32_GPIOH, 1, PBL_GPIO_PULL_DOWN),
                                              PBL_INPUT_KEY_DOWN, 40, false));

// Display: Sharp LS013B7DH01 on SPI2, see BOARD_CONFIG_DISPLAY
///////////////////////////////////////////////////////////////////////////////

PBL_DISPLAY_SHARP_LS013B7DH01_STM32_DEFINE(s_display, "display", CONFIG_PLATFORM_DISPLAY_WIDTH,
                                           CONFIG_PLATFORM_DISPLAY_HEIGHT);

// QSPI flash
///////////////////////////////////////////////////////////////////////////////

static QSPIPortState s_qspi_port_state;
static QSPIPort QSPI_PORT = {
  .state = &s_qspi_port_state,
  .clock_speed_hz = 50000000,
  .auto_polling_interval = 16,
  .cs_gpio = PBL_GPIO(STM32_GPIOB, 6, 0),
  .cs_af = GPIO_AF10_QUADSPI,
  .clk_gpio = PBL_GPIO(STM32_GPIOB, 2, 0),
  .clk_af = GPIO_AF9_QUADSPI,
  .data_gpio =
      {
        PBL_GPIO(STM32_GPIOC, 9, 0),
        PBL_GPIO(STM32_GPIOC, 10, 0),
        PBL_GPIO(STM32_GPIOC, 8, 0),
        PBL_GPIO(STM32_GPIOA, 1, 0),
      },
  .data_af = GPIO_AF9_QUADSPI,
  .flash_size = BOARD_NOR_FLASH_SIZE,
};

static QSPIFlashState s_qspi_flash_state;
static QSPIFlash QSPI_FLASH_DEVICE = {
  .state = &s_qspi_flash_state,
  .qspi = &QSPI_PORT,
  .default_fast_read_ddr_enabled = false,
};

PBL_FLASH_MX25U_DEFINE(s_flash, "flash", &QSPI_FLASH_DEVICE);

// I2C3: PMIC (and HRM on Pebble 2 HR)
///////////////////////////////////////////////////////////////////////////////

PBL_I2C_STM32F4_DEFINE(s_i2c3, "i2c3", I2C3, RCC_APB1Periph_I2C3, 400000,
                       PBL_GPIO(STM32_GPIOA, 8, 0), GPIO_AF_I2C3, PBL_GPIO(STM32_GPIOB, 8, 0),
                       GPIO_AF9_I2C3);
PBL_IRQ_CONNECT(I2C3_EV, 11, pbl_i2c_stm32f4_ev_irq_handler, &s_i2c3, 0);
PBL_IRQ_CONNECT(I2C3_ER, 11, pbl_i2c_stm32f4_er_irq_handler, &s_i2c3, 0);

// LED boost, shared by the backlight and the HRM LEDs
///////////////////////////////////////////////////////////////////////////////

PBL_GPIO_REGULATOR_DEFINE(BOARD_LED_BOOST, "led_boost", STM32_GPIOB, 13, 0, false);

// Backlight: TIM3 CH1, powered by the LED boost
///////////////////////////////////////////////////////////////////////////////

PBL_PWM_STM32_DEFINE(s_tim3, "tim3", TIM3, RCC_APB1Periph_TIM3, false, GPIO_AF_TIM3,
                     PBL_GPIO(STM32_GPIOC, 6, 0));

PBL_BACKLIGHT_PWM_DEFINE(s_backlight, "backlight", {}, PBL_PWM(&s_tim3.ctrl, 0, PBL_PWM_HZ(256), 0),
                         .supply = &BOARD_LED_BOOST.reg, .max_duty_cycle_percent = 67);

// Vibe: DRV2603 driven by TIM14 CH1
///////////////////////////////////////////////////////////////////////////////

PBL_PWM_STM32_DEFINE(s_tim14, "tim14", TIM14, RCC_APB1Periph_TIM14, false, GPIO_AF_TIM14,
                     PBL_GPIO(STM32_GPIOA, 7, 0));

PBL_VIBE_PWM_DEFINE(s_vibe, false, .pwm = PBL_PWM(&s_tim14.ctrl, 0, PBL_PWM_HZ(22000), 0),
                    .vsys_scale = 3300);

// Ambient light: phototransistor on ADC1 channel 13
///////////////////////////////////////////////////////////////////////////////

// Light sensor readings (3 s after the backlight went off) on a Pebble 2 in
// seven lighting conditions, against the middle of each condition's usual lux
// range. The ADC saturates in direct sunlight.
static const struct pbl_als_lux_point s_als_lux_table[] = {
  {19, 0},       // pitch dark
  {36, 2},       // dark room, light from a doorway
  {76, 10},      // dim room, one small lamp
  {178, 175},    // normal indoor light
  {620, 550},    // bright room, desk lamp
  {1186, 3000},  // outdoors in shade
  {4086, 10000}, // direct sunlight
};

static const struct pbl_als_scale s_als_scale = {
  .table = s_als_lux_table,
  .table_len = PBL_ARRAY_SIZE(s_als_lux_table),
};

PBL_ALS_STM32_ADC_DEFINE(s_als, &s_als_scale, .enable = PBL_GPIO(STM32_GPIOC, 0, 0),
                         .channel = ADC_Channel_13, .pin = PBL_GPIO(STM32_GPIOC, 3, 0),
                         .always_on = true);

// Accelerometer: BMA255 on SPI3, INT1 on PA6 and INT2 on PA3
///////////////////////////////////////////////////////////////////////////////

// Slope threshold tuned for 125 Hz
PBL_SENSOR_BMA255_DEFINE(s_bma255, PBL_SENSOR_MOUNT_MATRIX(-1, 0, 0, 0, -1, 0, 0, 0, -1),
                         .int1 = PBL_GPIO(STM32_GPIOA, 6, 0), .int2 = PBL_GPIO(STM32_GPIOA, 3, 0),
                         .shake_threshold = 64);

#ifdef CONFIG_HRM
// HRM: AS7000 (Pebble 2 HR only, probed at boot)
///////////////////////////////////////////////////////////////////////////////

static const struct pbl_i2c_dev I2C_SLAVE_AS7000 = PBL_I2C_DEV(&s_i2c3.bus, 0x30);

static HRMDeviceState s_hrm_state;
static HRMDevice HRM_DEVICE = {
  .state = &s_hrm_state,
  .i2c = &I2C_SLAVE_AS7000,
  // Shared with JTDI
  .int_exti = {EXTI_PortSourceGPIOA, 15},
  .int_gpio = PBL_GPIO(STM32_GPIOA, 15, 0),
  .enable = PBL_GPIO(STM32_GPIOC, 1, PBL_GPIO_ACTIVE_LOW),
  .led_supply = &BOARD_LED_BOOST.reg,
};
HRMDevice *const HRM = &HRM_DEVICE;
#endif

// PMIC
///////////////////////////////////////////////////////////////////////////////

PBL_CHARGER_AS3701B_DEFINE(s_as3701b, &s_i2c3.bus, 0x40, .int_gpio = PBL_GPIO(STM32_GPIOC, 7, 0),
                           .vbat_adc_channel = ADC_Channel_5,
                           .vbat_adc_pin = PBL_GPIO(STM32_GPIOA, 5, 0),
                           // Battery divider: R13 47k over R15 30.1k
                           .vbat_scale_numerator = 771, .vbat_scale_denominator = 301);

// Microphone
///////////////////////////////////////////////////////////////////////////////

static struct pbl_dma_stm32_state s_dfsdm_dma_state;
static const struct pbl_dma_stm32_stream DFSDM_DMA = {
  .state = &s_dfsdm_dma_state,
  .stream = DMA2_Stream6,
  .channel = DMA_Channel_3,
  .rcc = RCC_AHB1Periph_DMA2,
  .it_ht = DMA_IT_HTIF6,
  .it_tc = DMA_IT_TCIF6,
  .irqn = PBL_IRQN(DMA2_Stream6),
};
PBL_IRQ_CONNECT(DMA2_Stream6, 12, pbl_dma_stm32_irq_handler, &DFSDM_DMA, 0);

PBL_AUDIO_STM32_DFSDM_DEFINE(s_dfsdm, "dfsdm1", .filter = (DFSDM_TypeDef *)DFSDM1_Filter0_BASE,
                             .channel = DFSDM1_Channel2, .regular_channel = DFSDM_RegularChannel2,
                             .pdm_frequency = 2000000, .rcc_apb_periph = RCC_APB2Periph_DFSDM,
                             .dma = &DFSDM_DMA, .ck_gpio = PBL_GPIO(STM32_GPIOC, 2, 0),
                             .sd_gpio = PBL_GPIO(STM32_GPIOB, 14, 0), .gpio_af = GPIO_AF8_DFSDM1,
                             .power_on_delay_ms = 50, .settling_delay_ms = 0, .volume = 64,
                             .final_right_shift = 11);

PBL_AUDIO_CARD_DEFINE(s_mic, "mic", &s_dfsdm, nullptr, nullptr, 0, 0);

void board_early_init(void) {
}

void board_init(void) {
}
