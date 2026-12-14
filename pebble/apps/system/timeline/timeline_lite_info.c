/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! The timeline list's metadata and the functions the timeline layouts call, resident when the
//! list's code is an overlay.

#include "timeline.h"
#include "timeline_lite.h"

#include <pbl/i18n/i18n.h>

#include <applib/ui/action_bar_layer_private.h>
#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

TimelinePinWindow *g_timeline_lite_pin_window;

/////////////////////////////////////
// Public API
/////////////////////////////////////

Animation *timeline_animate_back_from_card(void) {
  if (g_timeline_lite_pin_window) {
    timeline_pin_window_pop(g_timeline_lite_pin_window);
  }
  return nullptr;
}

// The pin card keeps its text clear of an action bar on the left
bool timeline_layer_sidebar_is_on_right(void) {
  return action_bar_layer_is_on_right();
}

// The pin view of the timeline layouts is only used by the full timeline
int16_t timeline_layer_get_icon_offset_y(void) {
  return 0;
}

int16_t timeline_layer_get_icon_outer_inset(void) {
  return 0;
}

int16_t timeline_layer_get_pin_text_origin_x(void) {
  return 0;
}

uint16_t timeline_layer_get_ideal_sidebar_width(void) {
  return 0;
}

uint16_t timeline_layer_get_sidebar_arrow_width(void) {
  return 0;
}

/////////////////////////////////////
// App metadata
/////////////////////////////////////

const PebbleProcessMd *timeline_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(timeline_lite_app_main),
          // uuid: 79C76B48-6111-4E80-8DEB-3119EEBEF33E
          .uuid = TIMELINE_UUID_INIT,
          .visibility = ProcessVisibilityQuickLaunch,
        },
    .name = pbl_i18n_noop("Timeline Future"),
  };
  return &s_app_md.common;
}

const PebbleProcessMd *timeline_past_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(timeline_lite_app_main),
          .uuid = TIMELINE_PAST_UUID_INIT,
          .visibility = ProcessVisibilityQuickLaunch,
        },
    /// The title of Timeline Past in Quick Launch. If the translation is too long, cut out
    /// Timeline and only translate "Past".
    .name = pbl_i18n_noop("Timeline Past"),
  };
  return &s_app_md.common;
}

const PebbleProcessMd *timeline_full_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = APP_OVERLAY_MAIN(timeline_lite_app_main),
          .uuid = TIMELINE_FULL_UUID_INIT,
          .visibility = ProcessVisibilityShown,
        },
    .name = pbl_i18n_noop("Timeline"),
    .icon_resource_id = RESOURCE_ID_DAY_SEPARATOR_TINY,
  };
  return &s_app_md.common;
}
