/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include "app_overlay.h"

#include <inttypes.h>

#include <pbl/logging/logging.h>
#include <pbl/util/math.h>

#include <kernel/util/segment.h>
#include <resource/resource.h>

//! Where the overlays are linked (kernel/linker/sections/app-overlays.ld).
extern char __app_overlay_vma[];

void app_overlay_main(void) {
  PBL_LOG_ERR("App started without its overlay");
}

const struct app_overlay *app_overlay_find(const PebbleProcessMd *app_md) {
  for (size_t i = 0; i < g_num_app_overlays; i++) {
    if (g_app_overlays[i].get_info() == app_md) {
      return &g_app_overlays[i];
    }
  }
  return nullptr;
}

void *app_overlay_load(const struct app_overlay *overlay, MemorySegment *destination) {
  uint8_t *const start = (uint8_t *)__app_overlay_vma;
  if (destination->start != start) {
    PBL_LOG_ERR("App overlays are linked at %p, app code loads at %p", start, destination->start);
    return nullptr;
  }

  const uint32_t id = overlay->resource_id;
  const size_t size = resource_size(SYSTEM_APP, id);
  if ((size < sizeof(struct app_overlay_header)) || (size > memory_segment_get_size(destination))) {
    PBL_LOG_ERR("App overlay %" PRIu32 " has a bad size: %zu B", id, size);
    return nullptr;
  }
  if (resource_load_byte_range_system(SYSTEM_APP, id, 0, start, size) != size) {
    PBL_LOG_ERR("App overlay %" PRIu32 " could not be read", id);
    return nullptr;
  }

  const struct app_overlay_header *header = (const struct app_overlay_header *)start;
  if ((header->magic != APP_OVERLAY_MAGIC) || (overlay->entry >= APP_OVERLAY_MAX_ENTRIES) ||
      !header->entries[overlay->entry]) {
    PBL_LOG_ERR("App overlay %" PRIu32 " is invalid", id);
    return nullptr;
  }
  if (!memory_segment_split(destination, nullptr, PBL_DIV_ROUND_UP(size, 8) * 8)) {
    return nullptr;
  }

  PBL_LOG_DBG("Loaded app overlay %" PRIu32 ": %zu B", id, size);
  return (void *)header->entries[overlay->entry];
}
