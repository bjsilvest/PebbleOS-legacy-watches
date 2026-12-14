/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

// The devices of tintin.c that roles.yml gives roles to.

#include <pbl/drivers/als/stm32_adc.h>
#include <pbl/drivers/backlight.h>
#include <pbl/drivers/display/sharp_ls013b7dh01_stm32.h>
#include <pbl/drivers/flash.h>
#include <pbl/drivers/power/charger.h>
#include <pbl/drivers/sensor.h>
#include <pbl/drivers/uart/stm32f4.h>
#include <pbl/drivers/vibe/gpio.h>

#ifdef CONFIG_BACKLIGHT_IS31FL3196
#include <pbl/drivers/backlight/is31fl3196.h>
#endif

extern const struct pbl_uart_stm32f4 s_dbg_uart;
extern const struct pbl_display_sharp_stm32 s_display;
extern const struct pbl_flash s_flash;
extern const struct pbl_sensor s_lis3dh;
extern const struct pbl_sensor s_mag3110;
extern const struct pbl_vibe_gpio s_vibe;
extern const struct pbl_als_stm32_adc s_als;
extern const struct pbl_charger s_charger;

// The Pebble Steel (v2_0) has its backlight on an LED controller, the others on a PWM output.
#ifdef CONFIG_BACKLIGHT_IS31FL3196
extern const struct pbl_is31fl3196 s_is31fl3196;
#define TINTIN_BACKLIGHT (&s_is31fl3196.backlight)
#else
extern const struct pbl_backlight s_backlight;
#define TINTIN_BACKLIGHT (&s_backlight)
#endif
