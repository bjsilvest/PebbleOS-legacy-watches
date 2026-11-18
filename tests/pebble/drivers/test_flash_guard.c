/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/flash/flash_guard.h>

#include <clar.h>
#include <pbl/board/partitions.h>

static void prv_check_region(uint32_t begin, uint32_t end) {
  cl_assert(!flash_guard_is_protected(begin - 1, 1));
  cl_assert(!flash_guard_is_protected(begin - SUBSECTOR_SIZE_BYTES, SUBSECTOR_SIZE_BYTES));
  cl_assert(flash_guard_is_protected(begin, 1));
  cl_assert(flash_guard_is_protected(end - 1, 1));
  cl_assert(flash_guard_is_protected(begin - 1, 2));
  cl_assert(flash_guard_is_protected(end - 1, 2));
  cl_assert(flash_guard_is_protected(begin, end - begin));
  cl_assert(!flash_guard_is_protected(end, 1));
  cl_assert(!flash_guard_is_protected(begin, 0));
}

void test_flash_guard__prf(void) {
  prv_check_region(PART_SAFE_FIRMWARE_OFFSET, (PART_SAFE_FIRMWARE_OFFSET + PART_SAFE_FIRMWARE_SIZE));
}

void test_flash_guard__stock_shared_prf_storage(void) {
  // MFG info directly follows, so only check the start edge here.
  const uint32_t begin = PART_STOCK_SHARED_PRF_STORAGE_OFFSET;
  cl_assert(!flash_guard_is_protected(begin - 1, 1));
  cl_assert(flash_guard_is_protected(begin, 1));
  cl_assert(flash_guard_is_protected(begin - 1, 2));
}

void test_flash_guard__mfg_info(void) {
  const uint32_t begin = PART_MFG_INFO_OFFSET;
  const uint32_t end = (PART_MFG_INFO_OFFSET + PART_MFG_INFO_SIZE);
  cl_assert(flash_guard_is_protected(begin, 1));
  cl_assert(flash_guard_is_protected(end - 1, 1));
  cl_assert(flash_guard_is_protected(begin, end - begin));
}

void test_flash_guard__os_regions_writable(void) {
  cl_assert(!flash_guard_is_protected(
      PART_FIRMWARE_SLOT_1_OFFSET,
      (PART_FIRMWARE_SLOT_1_OFFSET + PART_FIRMWARE_SLOT_1_SIZE) - PART_FIRMWARE_SLOT_1_OFFSET));
  cl_assert(!flash_guard_is_protected(
      PART_SYSTEM_RESOURCES_BANK_1_OFFSET,
      (PART_SYSTEM_RESOURCES_BANK_1_OFFSET + PART_SYSTEM_RESOURCES_BANK_1_SIZE) - PART_SYSTEM_RESOURCES_BANK_1_OFFSET));
  cl_assert(!flash_guard_is_protected(PART_FILESYSTEM_OFFSET,
                                      (PART_FILESYSTEM_OFFSET + PART_FILESYSTEM_SIZE) - PART_FILESYSTEM_OFFSET));
  cl_assert(!flash_guard_is_protected(
      PART_SHARED_PRF_STORAGE_OFFSET,
      (PART_SHARED_PRF_STORAGE_OFFSET + PART_SHARED_PRF_STORAGE_SIZE) - PART_SHARED_PRF_STORAGE_OFFSET));
  cl_assert(!flash_guard_is_protected(PART_TZINFO_OFFSET, SUBSECTOR_SIZE_BYTES));
}

void test_flash_guard__oversized_length(void) {
  // A length that would wrap 32 bits must still be seen as covering PRF.
  cl_assert(flash_guard_is_protected(PART_FIRMWARE_SLOT_1_OFFSET, UINT32_MAX));
  // Resources bank 1 runs right up to PRF; overflowing it must be caught.
  cl_assert(flash_guard_is_protected(
      PART_SYSTEM_RESOURCES_BANK_1_OFFSET,
      (PART_SYSTEM_RESOURCES_BANK_1_OFFSET + PART_SYSTEM_RESOURCES_BANK_1_SIZE) - PART_SYSTEM_RESOURCES_BANK_1_OFFSET + 1));
}
