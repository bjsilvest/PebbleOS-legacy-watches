/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! Stock original Pebble layout of the Micron N25Q (4 MiB, or 6 MiB with
//! FLASH_LAYOUT_TINTIN_8MB): the stock bootloader's PRF, shared PRF storage
//! and MFG info stay where the stock firmware put them, and the filesystem is
//! the stock one's pieces in between.

#include <pbl/util/units.h>

//! The stock bootloader installs updates from here (its FIRMWARE_SCRATCH).
#define PART_SCRATCH_OFFSET 0x000000
#define PART_SCRATCH_SIZE   PBL_KIB(512)
#define PART_SCRATCH        PBL_FLASH_PARTITION(PART_SCRATCH)

#define PART_STOCK_SHARED_PRF_STORAGE_OFFSET 0x100000
#define PART_STOCK_SHARED_PRF_STORAGE_SIZE   PBL_KIB(64)
#define PART_STOCK_SHARED_PRF_STORAGE        PBL_FLASH_PARTITION(PART_STOCK_SHARED_PRF_STORAGE)

#define PART_MFG_INFO_OFFSET 0x110000
#define PART_MFG_INFO_SIZE   PBL_KIB(64)
#define PART_MFG_INFO        PBL_FLASH_PARTITION(PART_MFG_INFO)

#define PART_SYSTEM_RESOURCES_BANK_0_OFFSET 0x120000
#define PART_SYSTEM_RESOURCES_BANK_0_SIZE   PBL_KIB(256)
#define PART_SYSTEM_RESOURCES_BANK_0        PBL_FLASH_PARTITION(PART_SYSTEM_RESOURCES_BANK_0)

#define PART_SHARED_PRF_STORAGE_OFFSET 0x160000
#define PART_SHARED_PRF_STORAGE_SIZE   PBL_KIB(64)
#define PART_SHARED_PRF_STORAGE        PBL_FLASH_PARTITION(PART_SHARED_PRF_STORAGE)

#define PART_SAFE_FIRMWARE_OFFSET 0x200000
#define PART_SAFE_FIRMWARE_SIZE   PBL_KIB(512)
#define PART_SAFE_FIRMWARE        PBL_FLASH_PARTITION(PART_SAFE_FIRMWARE)

#define PART_SYSTEM_RESOURCES_BANK_1_OFFSET 0x280000
#define PART_SYSTEM_RESOURCES_BANK_1_SIZE   PBL_KIB(256)
#define PART_SYSTEM_RESOURCES_BANK_1        PBL_FLASH_PARTITION(PART_SYSTEM_RESOURCES_BANK_1)

//! The first piece of the filesystem; PART_FILESYSTEM_REGIONS lists them all.
#define PART_FILESYSTEM_OFFSET 0x2d0000
#define PART_FILESYSTEM_SIZE   PBL_KIB(320)
#define PART_FILESYSTEM        PBL_FLASH_PARTITION(PART_FILESYSTEM)

#define PART_DEBUG_DB_OFFSET 0x3e0000
#define PART_DEBUG_DB_SIZE   PBL_KIB(128)
#define PART_DEBUG_DB        PBL_FLASH_PARTITION(PART_DEBUG_DB)

#ifdef CONFIG_FLASH_LAYOUT_TINTIN_8MB
#define PART_FILESYSTEM_EXTRA_REGION(X) X(0x400000, 0x600000)
#define BOARD_NOR_FLASH_SIZE            PBL_MIB(6)
#else
#define PART_FILESYSTEM_EXTRA_REGION(X)
#define BOARD_NOR_FLASH_SIZE PBL_MIB(4)
#endif

//! The filesystem's pieces, in the order the stock firmware added them: the order is part of the
//! on-flash format.
#define PART_FILESYSTEM_REGIONS(X) \
  X(0x2d0000, 0x320000)            \
  X(0x2c0000, 0x2d0000)            \
  X(0x080000, 0x100000)            \
  X(0x320000, 0x3e0000)            \
  PART_FILESYSTEM_EXTRA_REGION(X)  \
  X(0x180000, 0x200000)
