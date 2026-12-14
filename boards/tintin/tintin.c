/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/als/stm32_adc.h>
#ifdef CONFIG_BACKLIGHT_IS31FL3196
#include <pbl/drivers/backlight/is31fl3196.h>
#else
#include <pbl/drivers/backlight/pwm.h>
#include <pbl/drivers/pwm/stm32.h>
#endif
#include <pbl/board.h>
#include <pbl/drivers/display/sharp_ls013b7dh01_stm32.h>
#include <pbl/drivers/flash/n25q.h>
#include <pbl/drivers/i2c/stm32f4.h>
#include <pbl/drivers/input/stm32_keys.h>
#include <pbl/drivers/power/charger/gpio_adc.h>
#include <pbl/drivers/regulator/gpio.h>
#include <pbl/drivers/sensor/accel/lis3dh.h>
#include <pbl/drivers/sensor/magnetometer/mag3110.h>
#include <pbl/drivers/uart/stm32f4.h>
#include <pbl/drivers/vibe/gpio.h>
#include <pbl/kernel/irq.h>
#include <pbl/util/units.h>

// Buttons
///////////////////////////////////////////////////////////////////////////////

PBL_STM32_KEYS_DEFINE(BUTTONS, "buttons",
                      PBL_INPUT_GPIO_KEYS_KEY("Back", PBL_GPIO(STM32_GPIOC, 3, PBL_GPIO_ACTIVE_LOW),
                                              PBL_INPUT_KEY_BACK, 40, false),
                      PBL_INPUT_GPIO_KEYS_KEY("Up", PBL_GPIO(STM32_GPIOA, 2, PBL_GPIO_ACTIVE_LOW),
                                              PBL_INPUT_KEY_UP, 40, false),
                      PBL_INPUT_GPIO_KEYS_KEY("Select",
                                              PBL_GPIO(STM32_GPIOC, 6, PBL_GPIO_ACTIVE_LOW),
                                              PBL_INPUT_KEY_SELECT, 40, false),
                      PBL_INPUT_GPIO_KEYS_KEY("Down", PBL_GPIO(STM32_GPIOA, 1, PBL_GPIO_ACTIVE_LOW),
                                              PBL_INPUT_KEY_DOWN, 40, false));

// Display: Sharp LS013B7DH01 on SPI2, see BOARD_CONFIG_DISPLAY
///////////////////////////////////////////////////////////////////////////////

PBL_DISPLAY_SHARP_LS013B7DH01_STM32_DEFINE(s_display, "display", CONFIG_PLATFORM_DISPLAY_WIDTH,
                                           CONFIG_PLATFORM_DISPLAY_HEIGHT);

// Flash: N25Q on SPI1, see BOARD_CONFIG_NOR_SPI
///////////////////////////////////////////////////////////////////////////////

#ifdef CONFIG_FLASH_LAYOUT_TINTIN_8MB
PBL_FLASH_N25Q_DEFINE(s_flash, "flash", PBL_MIB(8));
#else
PBL_FLASH_N25Q_DEFINE(s_flash, "flash", PBL_MIB(4));
#endif

// Debug UART
///////////////////////////////////////////////////////////////////////////////

static UARTDeviceState s_dbg_uart_state;
static UARTDevice DBG_UART_DEVICE = {
  .state = &s_dbg_uart_state,
  .periph = USART3,
  .rcc_apb_periph = RCC_APB1Periph_USART3,
#if defined(CONFIG_BOARD_TINTIN_V1_5) || defined(CONFIG_BOARD_TINTIN_V2_0)
  .tx = PBL_GPIO(STM32_GPIOD, 8, 0),
  .rx = PBL_GPIO(STM32_GPIOD, 9, 0),
#else
  .tx = PBL_GPIO(STM32_GPIOC, 10, 0),
  .rx = PBL_GPIO(STM32_GPIOC, 11, 0),
#endif
  .af = GPIO_AF_USART3,
  .irqn = PBL_IRQN(USART3),
};
PBL_IRQ_CONNECT(USART3, 13, uart_irq_handler, &DBG_UART_DEVICE, 0);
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
PBL_IRQ_CONNECT(USART1, 12, uart_irq_handler, BT_HCI_USART, 0);
#endif

// I2C1: accelerometer (and on v2_0 the backlight's LED controller)
///////////////////////////////////////////////////////////////////////////////

PBL_I2C_STM32F4_DEFINE(s_i2c1, "i2c1", I2C1, RCC_APB1Periph_I2C1, 400000,
                       PBL_GPIO(STM32_GPIOB, 8, 0), GPIO_AF_I2C1, PBL_GPIO(STM32_GPIOB, 7, 0),
                       GPIO_AF_I2C1);
PBL_IRQ_CONNECT(I2C1_EV, 12, pbl_i2c_stm32f4_ev_irq_handler, &s_i2c1, 0);
PBL_IRQ_CONNECT(I2C1_ER, 12, pbl_i2c_stm32f4_er_irq_handler, &s_i2c1, 0);

// Accelerometer: LIS3DH, data on PC8, clicks (the stock shake) on PC9, at the
// stock shake threshold
PBL_SENSOR_LIS3DH_DEFINE(s_lis3dh, &s_i2c1.bus, 0x19,
                         PBL_SENSOR_MOUNT_MATRIX(0, -1, 0, 1, 0, 0, 0, 0, -1),
                         .int1 = PBL_GPIO(STM32_GPIOC, 8, 0), .int2 = PBL_GPIO(STM32_GPIOC, 9, 0),
                         .shake_threshold = 0x7f);

#ifdef CONFIG_BACKLIGHT_IS31FL3196
// Backlight and status LED: IS31FL3196, shutdown line on PB5 (active = running)
PBL_IS31FL3196_DEFINE(s_is31fl3196, &s_i2c1.bus, 0x64, .sdb = PBL_GPIO(STM32_GPIOB, 5, 0),
                      // Battery voltage drop while the status LED is lit
                      .status_led_compensation_mv = 30);
#else
// Backlight: TIM3 CH2 (output 1)
PBL_PWM_STM32_DEFINE(s_tim3, "tim3", TIM3, RCC_APB1Periph_TIM3, false,
                     GPIO_AF_TIM3, [1] = PBL_GPIO(STM32_GPIOB, 5, 0));

PBL_BACKLIGHT_PWM_DEFINE(s_backlight, "backlight", {},
                         PBL_PWM(&s_tim3.ctrl, 1, PBL_PWM_HZ(256), 0));
#endif

// I2C2: magnetometer (and the unused MFi chip), on a switched 2.5 V rail
///////////////////////////////////////////////////////////////////////////////

PBL_GPIO_REGULATOR_DEFINE(BOARD_RAIL_2V5, "rail_2v5", STM32_GPIOH, 0, 0, false);

PBL_I2C_STM32F4_DEFINE(s_i2c2, "i2c2", I2C2, RCC_APB1Periph_I2C2, 400000,
                       PBL_GPIO(STM32_GPIOB, 10, 0), GPIO_AF_I2C2, PBL_GPIO(STM32_GPIOB, 11, 0),
                       GPIO_AF_I2C2);
PBL_IRQ_CONNECT(I2C2_EV, 12, pbl_i2c_stm32f4_ev_irq_handler, &s_i2c2, 0);
PBL_IRQ_CONNECT(I2C2_ER, 12, pbl_i2c_stm32f4_er_irq_handler, &s_i2c2, 0);

// Compass: MAG3110, data ready active high on PC4; the 2.5 V rail also feeds
// the unused Apple MFi chip and is on only while the compass is in use.
PBL_SENSOR_MAG3110_DEFINE(s_mag3110, &s_i2c2.bus, 0x0e,
                          PBL_SENSOR_MOUNT_MATRIX(0, 1, 0, -1, 0, 0, 0, 0, -1),
                          .int_gpio = PBL_GPIO(STM32_GPIOC, 4, 0), .supply = &BOARD_RAIL_2V5.reg);

// Vibe: switched, no strength control
#ifdef CONFIG_BOARD_TINTIN_BB2
PBL_VIBE_GPIO_DEFINE(s_vibe, PBL_GPIO(STM32_GPIOB, 13, 0));
#else
PBL_VIBE_GPIO_DEFINE(s_vibe, PBL_GPIO(STM32_GPIOB, 0, 0));
#endif

// Ambient light: phototransistor on ADC1 channel 12, powered by PD2; raw
// levels, no lux calibration
PBL_ALS_STM32_ADC_DEFINE(s_als, nullptr, .enable = PBL_GPIO(STM32_GPIOD, 2, 0),
                         .channel = ADC_Channel_12, .pin = PBL_GPIO(STM32_GPIOC, 2, 0));

// Charger: no PMIC. USB power and charging status on GPIOs (ev2_4 has no
// charger controls), the battery through 750k over 470k on ADC channel 10,
// with the stock driver's allowance for leakage.
PBL_CHARGER_GPIO_ADC_DEFINE(
    s_charger,
#ifndef CONFIG_BOARD_TINTIN_EV2_4
    .vusb_stat = PBL_GPIO(STM32_GPIOC, 13, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
    .chg_fast = PBL_GPIO(STM32_GPIOB, 6, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_OPEN_DRAIN),
    .chg_en = PBL_GPIO(STM32_GPIOB, 9, PBL_GPIO_OPEN_DRAIN),
#else
    .vusb_stat = PBL_GPIO(STM32_GPIOC, 12, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
#endif
    .chg_stat = PBL_GPIO(STM32_GPIOH, 1, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
    .vbat_adc_channel = ADC_Channel_10, .vbat_adc_pin = PBL_GPIO(STM32_GPIOC, 0, 0),
    .vbat_scale_numerator = 3599, .vbat_scale_denominator = 1373);

void board_early_init(void) {
  // The buttons' common line
  pbl_gpio_configure(&BOARD_BUTTON_COM, PBL_GPIO_OUTPUT_INACTIVE);
}

void board_init(void) {
}
