/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The Music app's metadata, resident when its code is an overlay.

#include "music.h"

#include <pbl/i18n/i18n.h>

#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

const PebbleProcessMd *music_app_get_info(void) {
  // [INTL] The app name should come from a standard app resource, so it's localizable.
  static const PebbleProcessMdSystem s_app_info = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(music_app_main),
          // UUID: 1f03293d-47af-4f28-b960-f2b02a6dd757
          .uuid =
              {0x1f, 0x03, 0x29, 0x3d, 0x47, 0xaf, 0x4f, 0x28, 0xb9, 0x60, 0xf2, 0xb0, 0x2a, 0x6d,
               0xd7, 0x57},
        },
    .name = pbl_i18n_noop("Music"),
    .icon_resource_id = RESOURCE_ID_AUDIO_CASSETTE_TINY,
  };
  return (const PebbleProcessMd *)&s_app_info;
}
