/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "dark_mode_service.h"
#include "event_service_client.h"

typedef struct DarkModeServiceState {
  DarkModeHandler handler;
  EventServiceInfo dark_mode_info;
} DarkModeServiceState;

void dark_mode_service_state_init(DarkModeServiceState *state);

//! Redraws the app's windows when dark mode changes: for system UI, which follows the system
//! theme. Shares the subscription with the app's handler.
void dark_mode_service_follow_system_theme(void);

//! Ends the subscription, when the app exits.
void dark_mode_service_deinit(void);

//! Redraws the visible window after a dark mode change (app.c).
void app_handle_dark_mode_change(void);
