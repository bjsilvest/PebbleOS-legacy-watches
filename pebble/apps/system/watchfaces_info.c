/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The Watchfaces app's metadata, resident when its code is an overlay.

#include "watchfaces.h"

#include <pbl/i18n/i18n.h>

#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

const PebbleProcessMd *watchfaces_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(watchfaces_app_main),
          // UUID: 18e443ce-38fd-47c8-84d5-6d0c775fbe55
          .uuid =
              {0x18, 0xe4, 0x43, 0xce, 0x38, 0xfd, 0x47, 0xc8, 0x84, 0xd5, 0x6d, 0x0c, 0x77, 0x5f,
               0xbe, 0x55},
        },
    .name = pbl_i18n_noop("Watchfaces"),
    .icon_resource_id = RESOURCE_ID_WATCHFACES_APP_GLANCE,
  };
  return (const PebbleProcessMd *)&s_app_md;
}
