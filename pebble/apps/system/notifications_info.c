/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The Notifications apps' metadata, resident when their code is an overlay.

#include "notifications.h"

#include <pbl/i18n/i18n.h>

#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

const PebbleProcessMd *notifications_app_get_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(notifications_app_main),
          // UUID: b2cae818-10f8-46df-ad2b-98ad2254a3c1
          .uuid =
              {0xb2, 0xca, 0xe8, 0x18, 0x10, 0xf8, 0x46, 0xdf, 0xad, 0x2b, 0x98, 0xad, 0x22, 0x54,
               0xa3, 0xc1},
        },
    .name = pbl_i18n_noop("Notifications"),
    .icon_resource_id = RESOURCE_ID_NOTIFICATIONS_APP_GLANCE,
  };
  return (const PebbleProcessMd *)&s_app_md;
}

const PebbleProcessMd *notifications_clear_history_app_get_info(void) {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(notifications_clear_history_app_main),
          .uuid = NOTIFICATIONS_CLEAR_HISTORY_UUID,
          .visibility = ProcessVisibilityQuickLaunch,
        },
    .name = pbl_i18n_noop("Clear Notification History"),
  };
  return (const PebbleProcessMd *)&s_app_md;
}
