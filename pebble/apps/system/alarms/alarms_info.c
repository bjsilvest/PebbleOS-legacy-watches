/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The Alarms app's metadata, resident when its code is an overlay.

#include "alarms.h"

#include <pbl/i18n/i18n.h>

#include <pebble/services/timeline/timeline.h>
#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

const PebbleProcessMd *alarms_app_get_info() {
  static const PebbleProcessMdSystem s_alarms_app_info = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(alarms_app_main),
          .uuid = UUID_ALARMS_DATA_SOURCE,
        },
    .name = pbl_i18n_noop("Alarms"),
    .icon_resource_id = RESOURCE_ID_ALARM_CLOCK_TINY,
  };
  return (const PebbleProcessMd *)&s_alarms_app_info;
}
