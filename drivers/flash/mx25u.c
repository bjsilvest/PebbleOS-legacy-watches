/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! Macronix MX25U64 on silk, on the STM32F412 QUADSPI.
//!
//! Stock firmware may have switched this part to individual block protection
//! (WPSEL, a one-time programmable bit). In that mode every block powers up
//! locked, so we unlock everything and lock again the regions this firmware
//! must never write (PRF, stock shared PRF storage, MFG info): a hardware
//! backstop for the flash guard. WPSEL itself is never set from here.

#include <errno.h>

#include <pbl/board/partitions.h>
#include <pbl/drivers/flash/mx25u.h>
#include <pbl/drivers/flash/qspi_flash.h>
#include <pbl/drivers/flash/qspi_flash_part_definitions.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

#include <system/status_codes.h>

static QSPIFlashPart QSPI_FLASH_PART = {
  .instructions =
      {
        .fast_read = 0x0B,
        .pp = 0x02,
        .erase_sector_4k = 0x20,
        .erase_block_64k = 0xD8,
        .write_enable = 0x06,
        .write_disable = 0x04,
        .rdsr1 = 0x05,
        .rdsr2 = 0x2B,
        .erase_suspend = 0xB0,
        .erase_resume = 0x30,
        .enter_low_power = 0xB9,
        .exit_low_power = 0xAB,
        .enter_quad_mode = 0x35,
        .reset_enable = 0x66,
        .reset = 0x99,
        .qspi_id = 0xAF,

        .block_lock = 0x36,
        .block_lock_status = 0x3C,
        .block_unlock_all = 0x98,

        // WPSEL (0x68) is deliberately absent: it cannot be undone.
        .read_protection_status = 0x2B,
      },
  .status_bit_masks =
      {
        .busy = 1 << 0,
        .write_enable = 1 << 1,
      },
  .flag_status_bit_masks =
      {
        .erase_suspend = 1 << 3,
      },
  .dummy_cycles =
      {
        .fast_read = 4,
      },
  .block_lock =
      {
        .has_lock_data = false,
        .locked_check = 0xff,
        .protection_enabled_mask = (1 << 7), // WPSEL in the security register
      },
  .reset_latency_ms = 13,
  .suspend_to_read_latency_us = 20,
  .standby_to_low_power_latency_us = 10,
  .low_power_to_standby_latency_us = 30,
  .supports_fast_read_ddr = false,
  .supports_block_lock = true,
  .qspi_id_value = 0x3725c2,
  .size = 0x800000,
  .name = "MX25U64",
};

//! Block locks are only available once WPSEL is set.
static bool s_block_lock_mode;

static QSPIFlash *prv_qspi(const struct pbl_flash *flash) {
  return container_of(flash, const struct pbl_flash_mx25u, flash)->qspi_flash;
}

static int prv_errno(status_t sc) {
  switch (sc) {
    case E_BUSY:
      return -EBUSY;
    case E_AGAIN:
      return -EAGAIN;
    case E_INVALID_ARGUMENT:
      return -EINVAL;
    case E_INVALID_OPERATION:
      return -EPERM;
    default:
      return FAILED(sc) ? -EIO : 0;
  }
}

//! Lock [start, end) with the part's lock granularity: 4K in the first and
//! last 64K blocks, 64K elsewhere.
static status_t prv_lock_range(QSPIFlash *qspi, uint32_t start, uint32_t end) {
  uint32_t block_addr = start;
  while (block_addr < end) {
    uint32_t block_size;
    if (WITHIN(block_addr, SECTOR_SIZE_BYTES, BOARD_NOR_FLASH_SIZE - SECTOR_SIZE_BYTES - 1)) {
      block_addr &= SECTOR_ADDR_MASK;
      block_size = SECTOR_SIZE_BYTES;
    } else {
      block_addr &= SUBSECTOR_ADDR_MASK;
      block_size = SUBSECTOR_SIZE_BYTES;
    }
    const status_t sc = qspi_flash_lock_sector(qspi, block_addr);
    if (FAILED(sc)) {
      return sc;
    }
    block_addr += block_size;
  }

  return S_SUCCESS;
}

static void prv_lock_stock_regions(QSPIFlash *qspi) {
  status_t sc = prv_lock_range(qspi, PART_SAFE_FIRMWARE_OFFSET,
                               PART_SAFE_FIRMWARE_OFFSET + PART_SAFE_FIRMWARE_SIZE);
  sc |= prv_lock_range(qspi, PART_STOCK_SHARED_PRF_STORAGE_OFFSET,
                       PART_MFG_INFO_OFFSET + PART_MFG_INFO_SIZE);
  if (FAILED(sc)) {
    PBL_LOG_ERR("Failed to lock PRF/MFG flash blocks");
  }
}

static int prv_init(const struct pbl_flash *flash) {
  QSPIFlash *qspi = prv_qspi(flash);

  qspi_flash_init(qspi, &QSPI_FLASH_PART, pbl_flash_in_coredump(flash));

  s_block_lock_mode = qspi_flash_protection_is_enabled(qspi);
  if (s_block_lock_mode) {
    // Every block powers up locked in this mode.
    qspi_flash_unlock_all(qspi);
    prv_lock_stock_regions(qspi);
  }

  return 0;
}

static int prv_read(const struct pbl_flash *flash, uint32_t addr, void *buf, size_t len) {
  if (len > 0U) {
    qspi_flash_read_blocking(prv_qspi(flash), addr, buf, len);
  }
  return 0;
}

static int prv_write(const struct pbl_flash *flash, uint32_t addr, const void *buf, size_t len) {
  QSPIFlash *qspi = prv_qspi(flash);
  const uint8_t *src = buf;

  while (len > 0U) {
    const int written = qspi_flash_write_page_begin(qspi, src, addr, len);
    if (written < 0) {
      return prv_errno(written);
    }

    status_t sc;
    while ((sc = qspi_flash_get_write_status(qspi)) == E_BUSY) {
    }
    if (FAILED(sc)) {
      return prv_errno(sc);
    }

    src += written;
    addr += (uint32_t)written;
    len -= (size_t)written;
  }

  return 0;
}

static int prv_erase(const struct pbl_flash *flash, uint32_t addr, uint32_t size) {
  if (size != SECTOR_SIZE_BYTES && size != SUBSECTOR_SIZE_BYTES) {
    return -EINVAL;
  }
  return prv_errno(qspi_flash_erase_begin(prv_qspi(flash), addr, size == SUBSECTOR_SIZE_BYTES));
}

static int prv_erase_status(const struct pbl_flash *flash) {
  return prv_errno(qspi_flash_is_erase_complete(prv_qspi(flash)));
}

static int prv_erase_suspend(const struct pbl_flash *flash) {
  const status_t sc = qspi_flash_erase_suspend(prv_qspi(flash), 0);
  return (sc == S_NO_ACTION_REQUIRED) ? 1 : prv_errno(sc);
}

static int prv_erase_resume(const struct pbl_flash *flash) {
  qspi_flash_erase_resume(prv_qspi(flash), 0);
  return 0;
}

static void prv_power_down(const struct pbl_flash *flash, pbl_flash_pm_fn_t fn, void *arg) {
  QSPIFlash *qspi = prv_qspi(flash);

  qspi_flash_set_lower_power_mode(qspi, true);
  fn(arg);
  qspi_flash_set_lower_power_mode(qspi, false);
}

const struct pbl_flash_ops pbl_flash_mx25u_ops = {
  .init = prv_init,
  .read = prv_read,
  .write = prv_write,
  .erase = prv_erase,
  .erase_status = prv_erase_status,
  .erase_suspend = prv_erase_suspend,
  .erase_resume = prv_erase_resume,
  .power_down = prv_power_down,
};
