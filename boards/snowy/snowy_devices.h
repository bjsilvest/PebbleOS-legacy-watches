/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

// The devices of snowy.c that roles.yml gives roles to.

#include <pbl/drivers/als/stm32_adc.h>
#include <pbl/drivers/audio.h>
#include <pbl/drivers/backlight.h>
#include <pbl/drivers/display/ice40lp.h>
#include <pbl/drivers/flash/s29vs.h>
#include <pbl/drivers/power/charger.h>
#include <pbl/drivers/sensor.h>
#include <pbl/drivers/uart/stm32f4.h>
#include <pbl/drivers/vibe/pwm.h>

extern const struct pbl_uart_stm32f4 s_dbg_uart;
extern const struct pbl_display_ice40lp s_display;
extern const struct pbl_backlight s_backlight;
extern const struct pbl_vibe_pwm s_vibe;
extern const struct pbl_sensor s_mag3110;
extern const struct pbl_als_stm32_adc s_als;
extern const struct pbl_sensor s_bmi160;
extern const struct pbl_flash s_flash;
extern const struct pbl_audio s_mic;
extern const struct pbl_charger s_max14690;
