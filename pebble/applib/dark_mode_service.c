/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "dark_mode_service.h"

#include "dark_mode_service_private.h"
#include "event_service_client.h"

#include <kernel/events.h>
#include <process_state/app_state/app_state.h>
#include <shell/system_theme.h>
#include <syscall/syscall.h>

#ifdef CONFIG_DARK_MODE

// One subscription serves both the system UI's redraw and the app's handler.
static void prv_handle_dark_mode_change(PebbleEvent *e, void *context) {
  if (system_theme_is_system_ui()) {
    app_handle_dark_mode_change();
  }
  DarkModeServiceState *state = app_state_get_dark_mode_service_state();
  if (state->handler) {
    state->handler(sys_dark_mode_is_active());
  }
}

void dark_mode_service_subscribe(DarkModeHandler handler) {
  dark_mode_service_unsubscribe();
  if (!handler) {
    return;
  }
  DarkModeServiceState *state = app_state_get_dark_mode_service_state();
  state->handler = handler;
  event_service_client_subscribe(&state->dark_mode_info);
}

void dark_mode_service_unsubscribe(void) {
  DarkModeServiceState *state = app_state_get_dark_mode_service_state();
  if (state->handler) {
    state->handler = nullptr;
    // System UI keeps the subscription for its redraw
    if (!system_theme_is_system_ui()) {
      event_service_client_unsubscribe(&state->dark_mode_info);
    }
  }
}

void dark_mode_service_follow_system_theme(void) {
  event_service_client_subscribe(&app_state_get_dark_mode_service_state()->dark_mode_info);
}

void dark_mode_service_deinit(void) {
  DarkModeServiceState *state = app_state_get_dark_mode_service_state();
  state->handler = nullptr;
  event_service_client_unsubscribe(&state->dark_mode_info);
}

bool dark_mode_service_peek(void) {
  return sys_dark_mode_is_active();
}

void dark_mode_service_state_init(DarkModeServiceState *state) {
  *state = (DarkModeServiceState){
    .dark_mode_info = {
      .type = PEBBLE_DARK_MODE_CHANGE_EVENT,
      .handler = prv_handle_dark_mode_change,
    },
  };
}

#else

// No dark mode: apps only ever see light mode.

void dark_mode_service_subscribe(DarkModeHandler handler) {
}

void dark_mode_service_unsubscribe(void) {
}

bool dark_mode_service_peek(void) {
  return false;
}

#endif
