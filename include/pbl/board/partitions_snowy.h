/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! Stock Pebble Time and Time Round layout of the 16 MiB Spansion S29VS NOR: the stock
//! bootloader's PRF, shared PRF storage and MFG info (with the boot FPGA bitstream) stay where the
//! stock firmware put them. Sectors are 128 KiB, but for the four 32 KiB bottom boot sectors that
//! hold the debug log.

#include <pbl/util/units.h>

#define PART_DEBUG_DB_OFFSET 0x0000000
#define PART_DEBUG_DB_SIZE   PBL_KIB(128)
#define PART_DEBUG_DB        PBL_FLASH_PARTITION(PART_DEBUG_DB)

#define PART_SHARED_PRF_STORAGE_OFFSET 0x0020000
#define PART_SHARED_PRF_STORAGE_SIZE   PBL_KIB(128)
#define PART_SHARED_PRF_STORAGE        PBL_FLASH_PARTITION(PART_SHARED_PRF_STORAGE)

// 0x040000 - 0x0C0000 reserved by the stock layout

//! The stock firmware's own shared PRF storage, read once to import its pairing.
#define PART_STOCK_SHARED_PRF_STORAGE_OFFSET 0x00c0000
#define PART_STOCK_SHARED_PRF_STORAGE_SIZE   PBL_KIB(128)
#define PART_STOCK_SHARED_PRF_STORAGE        PBL_FLASH_PARTITION(PART_STOCK_SHARED_PRF_STORAGE)

#define PART_MFG_INFO_OFFSET 0x00e0000
#define PART_MFG_INFO_SIZE   PBL_KIB(128)
#define PART_MFG_INFO        PBL_FLASH_PARTITION(PART_MFG_INFO)

//! The stock bootloader installs updates from here (its FIRMWARE_SCRATCH).
#define PART_SCRATCH_OFFSET 0x0100000
#define PART_SCRATCH_SIZE   PBL_MIB(1)
#define PART_SCRATCH        PBL_FLASH_PARTITION(PART_SCRATCH)

#define PART_SAFE_FIRMWARE_OFFSET 0x0200000
#define PART_SAFE_FIRMWARE_SIZE   PBL_MIB(1)
#define PART_SAFE_FIRMWARE        PBL_FLASH_PARTITION(PART_SAFE_FIRMWARE)

#define PART_SYSTEM_RESOURCES_BANK_0_OFFSET 0x0300000
#define PART_SYSTEM_RESOURCES_BANK_0_SIZE   PBL_KIB(512)
#define PART_SYSTEM_RESOURCES_BANK_0        PBL_FLASH_PARTITION(PART_SYSTEM_RESOURCES_BANK_0)

#define PART_SYSTEM_RESOURCES_BANK_1_OFFSET 0x0380000
#define PART_SYSTEM_RESOURCES_BANK_1_SIZE   PBL_KIB(512)
#define PART_SYSTEM_RESOURCES_BANK_1        PBL_FLASH_PARTITION(PART_SYSTEM_RESOURCES_BANK_1)

#define PART_FILESYSTEM_OFFSET 0x0400000
#define PART_FILESYSTEM_SIZE   PBL_MIB(12)
#define PART_FILESYSTEM        PBL_FLASH_PARTITION(PART_FILESYSTEM)

//! The S29VS mapped by the FMC, for resources read in place.
#define FLASH_MEMORY_MAPPABLE_ADDRESS 0x60000000U

//! Bottom boot sectors, the only ones smaller than 128 KiB.
#define BOTTOM_BOOT_REGION_END  0x20000
#define BOTTOM_BOOT_SECTOR_SIZE 0x8000

//! The stock firmware's filesystem pages and debug log blocks.
#define FLASH_FILESYSTEM_BLOCK_SIZE 0x2000
#define FLASH_DEBUG_DB_BLOCK_SIZE   BOTTOM_BOOT_SECTOR_SIZE

#define BOARD_NOR_FLASH_SIZE PBL_MIB(16)
