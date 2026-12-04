/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! System apps whose code runs from app RAM (CONFIG_APP_OVERLAYS). Each one is linked at the
//! address the app manager loads a system app's code to and ships as a system resource; the
//! loader copies it into app RAM when the app starts. Only the app's metadata stays resident.

#include <stdint.h>

#include <pbl/kernel/compiler.h>

#include <process_management/pebble_process_md.h>

typedef struct MemorySegment MemorySegment;

#define APP_OVERLAY_MAGIC 0x4c564f50 // "POVL"

//! Apps that share their code, such as an app and its quick launch action.
#define APP_OVERLAY_MAX_ENTRIES 2

//! At the start of every overlay.
struct app_overlay_header {
  uint32_t magic;
  PebbleMain entries[APP_OVERLAY_MAX_ENTRIES];
};

struct app_overlay {
  const PebbleProcessMd *(*get_info)(void);
  uint32_t resource_id;
  //! Which of the overlay's entry points the app starts at
  uint32_t entry;
};

#ifdef CONFIG_APP_OVERLAYS
//! In the app's code: names its entry points to the loader.
#define APP_OVERLAY_ENTRY(...)                                                      \
  static const struct app_overlay_header s_app_overlay_header PBL_USED PBL_SECTION( \
      ".app_overlay.header") = {APP_OVERLAY_MAGIC, {__VA_ARGS__}}
//! In the app's resident metadata, for main_func: the code is not resident.
#define APP_OVERLAY_MAIN(main) app_overlay_main
#else
#define APP_OVERLAY_ENTRY(...)
#define APP_OVERLAY_MAIN(main) (main)
#endif

//! The overlay apps, defined with the apps.
extern const struct app_overlay g_app_overlays[];
extern const size_t g_num_app_overlays;

//! main_func of an overlay app's metadata, only run if the app was started without its overlay.
void app_overlay_main(void);

//! @return the overlay of the app, nullptr if it is not an overlay app
const struct app_overlay *app_overlay_find(const PebbleProcessMd *app_md);

//! Loads the overlay at the start of destination and splits it off.
//! @return the app's entry point, nullptr if the overlay could not be loaded
void *app_overlay_load(const struct app_overlay *overlay, MemorySegment *destination);
