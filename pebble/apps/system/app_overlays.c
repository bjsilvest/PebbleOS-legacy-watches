/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! The system apps that run from app RAM (CONFIG_APP_OVERLAYS). Each needs a resource
//! APP_OVERLAY_<NAME> in the board's resource map and a pbl_app_overlay() in CMakeLists.txt.

#include "alarms/alarms.h"
#include "app_fetch_ui.h"
#include "music.h"
#include "notifications.h"
#include "send_text/send_text.h"
#include "timeline/timeline.h"
#include "watchfaces.h"

#include <pbl/util/size.h>

#include <process_management/app_overlay.h>
#include <resource/resource_ids.auto.h>

const struct app_overlay g_app_overlays[] = {
  {music_app_get_info, RESOURCE_ID_APP_OVERLAY_MUSIC},
  {alarms_app_get_info, RESOURCE_ID_APP_OVERLAY_ALARMS},
  {send_text_app_get_md, RESOURCE_ID_APP_OVERLAY_SEND_TEXT},
  {app_fetch_ui_get_app_info, RESOURCE_ID_APP_OVERLAY_APP_FETCH},
  {watchfaces_get_app_info, RESOURCE_ID_APP_OVERLAY_WATCHFACES},
  {notifications_app_get_info, RESOURCE_ID_APP_OVERLAY_NOTIFICATIONS, 0},
  {notifications_clear_history_app_get_info, RESOURCE_ID_APP_OVERLAY_NOTIFICATIONS, 1},
#ifdef CONFIG_TIMELINE_LITE
  {timeline_get_app_info, RESOURCE_ID_APP_OVERLAY_TIMELINE},
  {timeline_past_get_app_info, RESOURCE_ID_APP_OVERLAY_TIMELINE},
  {timeline_full_get_app_info, RESOURCE_ID_APP_OVERLAY_TIMELINE},
#endif
};
const size_t g_num_app_overlays = PBL_ARRAY_SIZE(g_app_overlays);
