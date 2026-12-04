/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! The system resources' version with CONFIG_APP_OVERLAYS: the pack holds code linked with the
//! firmware, so the build patches its CRC into .sysres_version after the link. Built without
//! LTO, which would fold the placeholder into its users.

#include "resource.h"

#include <pbl/kernel/compiler.h>

#include <resource/resource_version.auto.h>

PBL_USED PBL_SECTION(".sysres_version") const ResourceVersion g_system_resource_version = {
  .crc = 0,
  .timestamp = 0,
};
