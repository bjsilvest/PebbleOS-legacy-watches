/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The Send Text app's metadata, resident when its code is an overlay.

#include "send_text.h"

#include <pbl/i18n/i18n.h>

#include <pebble/services/send_text_service.h>
#include <pebble/services/timeline/timeline.h>
#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

static const PebbleProcessMdSystem s_send_text_app_info = {
  .common =
      {
        .main_func = APP_OVERLAY_MAIN(send_text_app_main),
        .uuid = UUID_SEND_TEXT_DATA_SOURCE,
      },
  .name = pbl_i18n_noop("Send Text"),
  .icon_resource_id = RESOURCE_ID_SEND_TEXT_APP_GLANCE,
};

const PebbleProcessMd *send_text_app_get_md(void) {
  return (const PebbleProcessMd *)&s_send_text_app_info;
}

const PebbleProcessMd *send_text_app_get_info(void) {
  // If the phone doesn't support this app, we will act as if it's not installed by returning NULL
  const bool app_supported = send_text_service_is_send_text_supported();
  return app_supported ? send_text_app_get_md() : nullptr;
}
