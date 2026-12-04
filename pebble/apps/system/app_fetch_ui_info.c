/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The app fetch screen's metadata, resident when its code is an overlay.

#include "app_fetch_ui.h"

#include <process_management/app_overlay.h>

const PebbleProcessMd *app_fetch_ui_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(app_fetch_ui_main),
          .visibility = ProcessVisibilityHidden,
          // UUID: 674271bc-f4fa-4536-97f3-8849a5ba75a4
          .uuid =
              {0x67, 0x42, 0x71, 0xbc, 0xf4, 0xfa, 0x45, 0x36, 0x97, 0xf3, 0x88, 0x49, 0xa5, 0xba,
               0x75, 0xa4},
        },
    .name = "App Fetch",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
