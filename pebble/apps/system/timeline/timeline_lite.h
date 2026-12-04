/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "pin_window.h"

//! The pin card of the running timeline list, nullptr when it is not running. Resident, so the
//! timeline layouts can close the card while the list's code is an overlay.
extern TimelinePinWindow *g_timeline_lite_pin_window;

//! The app's entry point, for its metadata.
void timeline_lite_app_main(void);
