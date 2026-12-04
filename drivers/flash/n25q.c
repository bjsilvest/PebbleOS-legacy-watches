/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

//! Micron N25Q032 SPI NOR (original Pebble), on a plain SPI bus with a
//! software chip select. Transfers are polled. Commands from the stock
//! micron_n25q driver; the safe firmware (PRF) is held locked with the
//! volatile sector lock register, as the stock firmware did.

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <pbl/board.h>
#include <pbl/board/partitions.h>
#include <pbl/drivers/flash/n25q.h>
#include <pbl/drivers/gpio/stm32.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/delay.h>
#include <pbl/task_wdt/task_wdt.h>

#include <pbl/soc/stm32/regs.h>

#define CMD_WRITE_ENABLE          0x06
#define CMD_READ_STATUS_REG       0x05
#define CMD_READ_FLAG_STATUS_REG  0x70
#define CMD_CLEAR_FLAG_STATUS_REG 0x50
#define CMD_READ                  0x03
#define CMD_READ_ID               0x9F
#define CMD_PAGE_PROGRAM          0x02
#define CMD_ERASE_SUBSECTOR       0x20
#define CMD_ERASE_SECTOR          0xD8
#define CMD_DEEP_SLEEP            0xB9
#define CMD_WAKE                  0xAB
#define CMD_SUSPEND               0x75
#define CMD_RESUME                0x7A
#define CMD_WRITE_LOCK_REGISTER   0xE5

#define STATUS_WRITE_IN_PROGRESS (1 << 0)

#define FLAG_SECTOR_LOCKED     (1 << 1)
#define FLAG_PROGRAM_SUSPENDED (1 << 2)
#define FLAG_PROGRAM_ERROR     (1 << 4)
#define FLAG_ERASE_ERROR       (1 << 5)
#define FLAG_ERASE_SUSPENDED   (1 << 6)

#define LOCK_SECTOR_WRITE (1 << 0)

#define N25Q_PAGE_SIZE      256U
#define N25Q_SECTOR_SIZE     0x10000U
#define N25Q_SUBSECTOR_SIZE  0x1000U

// The ID's last byte: log2 of the size in bytes
#define ID_CAPACITY_8MB 0x17

// tRES1: deep power-down release time.
#define WAKE_DELAY_US 30

// Maximum erase times, from the datasheet, plus margin
#define SECTOR_ERASE_MAX_MS    3500U
#define SUBSECTOR_ERASE_MAX_MS 1000U
#define ERASE_POLL_MS          10U

static uint32_t s_num_flash_uses;
static bool s_deep_sleep;

///////////////////////////////////////////////////////////////////////////////
// SPI

static void prv_select(void) {
  pbl_gpio_set(&BOARD_CONFIG_NOR_SPI.scs, true);
}

static void prv_deselect(void) {
  SPI_TypeDef *const spi = BOARD_CONFIG_NOR_SPI.spi;
  while (spi->SR & SPI_SR_BSY) {
  }
  pbl_gpio_set(&BOARD_CONFIG_NOR_SPI.scs, false);
  // tSHSL: 50 ns between commands
  pbl_busy_wait_us(1);
}

static uint8_t prv_xfer(uint8_t byte) {
  SPI_TypeDef *const spi = BOARD_CONFIG_NOR_SPI.spi;
  while (!(spi->SR & SPI_SR_TXE)) {
  }
  spi->DR = byte;
  while (!(spi->SR & SPI_SR_RXNE)) {
  }
  return (uint8_t)spi->DR;
}

static void prv_send_addr(uint32_t addr) {
  PBL_ASSERTN((addr & 0xff000000) == 0);
  prv_xfer((uint8_t)(addr >> 16));
  prv_xfer((uint8_t)(addr >> 8));
  prv_xfer((uint8_t)addr);
}

static void prv_cmd(uint8_t cmd) {
  prv_select();
  prv_xfer(cmd);
  prv_deselect();
}

static uint8_t prv_read_reg(uint8_t cmd) {
  prv_select();
  prv_xfer(cmd);
  const uint8_t val = prv_xfer(0);
  prv_deselect();
  return val;
}

static void prv_wait_ready(void) {
  while (prv_read_reg(CMD_READ_STATUS_REG) & STATUS_WRITE_IN_PROGRESS) {
  }
}

static void prv_hw_init(void) {
  RCC_APB2PeriphClockCmd(BOARD_CONFIG_NOR_SPI.spi_rcc, ENABLE);

  pbl_gpio_stm32_af(&BOARD_CONFIG_NOR_SPI.sclk, BOARD_CONFIG_NOR_SPI.spi_af, PBL_GPIO_PULL_DOWN,
                    GPIO_Speed_50MHz);
  pbl_gpio_stm32_af(&BOARD_CONFIG_NOR_SPI.miso, BOARD_CONFIG_NOR_SPI.spi_af, 0, GPIO_Speed_50MHz);
  pbl_gpio_stm32_af(&BOARD_CONFIG_NOR_SPI.mosi, BOARD_CONFIG_NOR_SPI.spi_af, 0, GPIO_Speed_50MHz);
  pbl_gpio_configure(&BOARD_CONFIG_NOR_SPI.scs, PBL_GPIO_OUTPUT_INACTIVE);

  // SPI1 is on APB2 (48 MHz): /2 gives 24 MHz, well under the 54 MHz read limit.
  SPI_InitTypeDef spi_cfg;
  SPI_I2S_DeInit(BOARD_CONFIG_NOR_SPI.spi);
  SPI_StructInit(&spi_cfg);
  spi_cfg.SPI_Direction = SPI_Direction_2Lines_FullDuplex;
  spi_cfg.SPI_Mode = SPI_Mode_Master;
  spi_cfg.SPI_DataSize = SPI_DataSize_8b;
  spi_cfg.SPI_CPOL = SPI_CPOL_Low;
  spi_cfg.SPI_CPHA = SPI_CPHA_1Edge;
  spi_cfg.SPI_NSS = SPI_NSS_Soft;
  spi_cfg.SPI_BaudRatePrescaler = SPI_BaudRatePrescaler_2;
  spi_cfg.SPI_FirstBit = SPI_FirstBit_MSB;
  SPI_Init(BOARD_CONFIG_NOR_SPI.spi, &spi_cfg);
  SPI_Cmd(BOARD_CONFIG_NOR_SPI.spi, ENABLE);
}

///////////////////////////////////////////////////////////////////////////////
// Use counting: the SPI clock runs only while the flash is in use

static void prv_use(void) {
  if (s_num_flash_uses == 0) {
    RCC_APB2PeriphClockCmd(BOARD_CONFIG_NOR_SPI.spi_rcc, ENABLE);
  }
  s_num_flash_uses++;
}

static void prv_release(void) {
  PBL_ASSERTN(s_num_flash_uses > 0);
  s_num_flash_uses--;
  if (s_num_flash_uses == 0) {
    RCC_APB2PeriphClockCmd(BOARD_CONFIG_NOR_SPI.spi_rcc, DISABLE);
  }
}

static void prv_wake(void) {
  prv_cmd(CMD_WAKE);
  pbl_busy_wait_us(WAKE_DELAY_US);
  s_deep_sleep = false;
}

// PRF stays locked until the next power cycle: nothing here ever unlocks it.
static void prv_lock_prf(void) {
  for (uint32_t addr = PART_SAFE_FIRMWARE_OFFSET;
       addr < PART_SAFE_FIRMWARE_OFFSET + PART_SAFE_FIRMWARE_SIZE; addr += N25Q_SECTOR_SIZE) {
    prv_cmd(CMD_WRITE_ENABLE);
    prv_select();
    prv_xfer(CMD_WRITE_LOCK_REGISTER);
    prv_send_addr(addr);
    prv_xfer(LOCK_SECTOR_WRITE);
    prv_deselect();
  }
}

#ifdef CONFIG_FLASH_LAYOUT_TINTIN_8MB
static uint32_t prv_read_id(void) {
  prv_select();
  prv_xfer(CMD_READ_ID);
  uint32_t id = (uint32_t)prv_xfer(0) << 16;
  id |= (uint32_t)prv_xfer(0) << 8;
  id |= prv_xfer(0);
  prv_deselect();
  return id;
}
#endif

static int prv_status(uint8_t suspended_flag, uint8_t error_flag) {
  prv_use();
  const uint8_t status = prv_read_reg(CMD_READ_STATUS_REG);
  const uint8_t flags = prv_read_reg(CMD_READ_FLAG_STATUS_REG);
  prv_release();

  if (status & STATUS_WRITE_IN_PROGRESS) {
    return -EBUSY;
  }
  if (flags & suspended_flag) {
    return -EAGAIN;
  }
  if (flags & (error_flag | FLAG_SECTOR_LOCKED)) {
    return -EIO;
  }
  return 0;
}

// Flash class operations
///////////////////////////////////////////////////////////////////////////////

static int prv_op_init(const struct pbl_flash *flash) {
  prv_hw_init();
  prv_use();
  // The flash may still be in deep power-down from before a reset
  prv_wake();
  prv_wait_ready();
  // An erase suspended before a reset stays suspended and blocks new erases: finish it
  if (prv_read_reg(CMD_READ_FLAG_STATUS_REG) & FLAG_ERASE_SUSPENDED) {
    prv_cmd(CMD_RESUME);
    prv_wait_ready();
  }
  prv_cmd(CMD_CLEAR_FLAG_STATUS_REG);
  prv_lock_prf();
#ifdef CONFIG_FLASH_LAYOUT_TINTIN_8MB
  const uint32_t id = prv_read_id();
#endif
  prv_release();
#ifdef CONFIG_FLASH_LAYOUT_TINTIN_8MB
  // A 4 MiB part ignores the address's top bits, so the filesystem's region
  // past 4 MiB would overwrite the firmware scratch and resources.
  if (!pbl_flash_in_coredump(flash)) {
    PBL_ASSERT((id & 0xff) >= ID_CAPACITY_8MB, "Flash is smaller than 8 MiB");
  }
#else
  (void)flash;
#endif
  return 0;
}

static int prv_op_read(const struct pbl_flash *flash, uint32_t addr, void *buf, size_t len) {
  (void)flash;
  uint8_t *out = buf;

  prv_use();
  prv_select();
  // Plain read, as stock: no dummy cycles, fine at our SPI clock.
  prv_xfer(CMD_READ);
  prv_send_addr(addr);
  for (size_t i = 0; i < len; i++) {
    out[i] = prv_xfer(0);
  }
  prv_deselect();
  prv_release();
  return 0;
}

static bool prv_program(uint32_t addr, const uint8_t *in, size_t count) {
  prv_wait_ready();
  prv_cmd(CMD_CLEAR_FLAG_STATUS_REG);
  prv_cmd(CMD_WRITE_ENABLE);
  prv_select();
  prv_xfer(CMD_PAGE_PROGRAM);
  prv_send_addr(addr);
  for (size_t i = 0; i < count; i++) {
    prv_xfer(in[i]);
  }
  prv_deselect();
  prv_wait_ready();

  return !(prv_read_reg(CMD_READ_FLAG_STATUS_REG) & (FLAG_PROGRAM_ERROR | FLAG_SECTOR_LOCKED));
}

// Blank, except for [skip, skip + skip_len) which a failed program may have partly written
static bool prv_is_blank_except(uint32_t base, uint32_t size, uint32_t skip, size_t skip_len) {
  bool blank = true;

  prv_select();
  prv_xfer(CMD_READ);
  prv_send_addr(base);
  for (uint32_t addr = base; blank && addr < base + size; addr++) {
    const uint8_t byte = prv_xfer(0);
    blank = (byte == 0xff) || (addr >= skip && addr < skip + skip_len);
  }
  prv_deselect();

  return blank;
}

static bool prv_erase_sync(uint8_t cmd, uint32_t base, uint32_t max_ms) {
  prv_cmd(CMD_CLEAR_FLAG_STATUS_REG);
  prv_cmd(CMD_WRITE_ENABLE);
  prv_select();
  prv_xfer(cmd);
  prv_send_addr(base);
  prv_deselect();

  for (uint32_t ms = 0U; prv_read_reg(CMD_READ_STATUS_REG) & STATUS_WRITE_IN_PROGRESS;
       ms += ERASE_POLL_MS) {
    if (ms >= max_ms) {
      return false;
    }
    pbl_sleep_ms(ERASE_POLL_MS);
    // Other threads may be waiting on the flash
    pbl_task_wdt_feed_all();
  }

  return !(prv_read_reg(CMD_READ_FLAG_STATUS_REG) & (FLAG_ERASE_ERROR | FLAG_SECTOR_LOCKED));
}

// An erase cut short by a reset or power loss can leave cells that read blank but fail to
// program, and blank areas are never erased again. When the area holds no data, erase it
// for real so that the program can be retried.
static bool prv_repair(uint32_t addr, size_t count) {
  if (prv_read_reg(CMD_READ_FLAG_STATUS_REG) &
      (FLAG_SECTOR_LOCKED | FLAG_ERASE_SUSPENDED | FLAG_PROGRAM_SUSPENDED)) {
    return false;
  }

  const uint32_t sector = addr & ~(N25Q_SECTOR_SIZE - 1U);
  if (prv_is_blank_except(sector, N25Q_SECTOR_SIZE, addr, count)) {
    return prv_erase_sync(CMD_ERASE_SECTOR, sector, SECTOR_ERASE_MAX_MS);
  }

  const uint32_t subsector = addr & ~(N25Q_SUBSECTOR_SIZE - 1U);
  if (prv_is_blank_except(subsector, N25Q_SUBSECTOR_SIZE, addr, count)) {
    return prv_erase_sync(CMD_ERASE_SUBSECTOR, subsector, SUBSECTOR_ERASE_MAX_MS);
  }

  return false;
}

static int prv_op_write(const struct pbl_flash *flash, uint32_t addr, const void *buf,
                        size_t len) {
  const uint8_t *in = buf;

  prv_use();
  while (len > 0U) {
    // Stay within the page: past its end the write would wrap to its start.
    const size_t room = N25Q_PAGE_SIZE - (addr % N25Q_PAGE_SIZE);
    const size_t count = (len < room) ? len : room;

    // No repair while dumping core: it cannot sleep, and its erases are never skipped
    if (!prv_program(addr, in, count) &&
        (pbl_flash_in_coredump(flash) || !prv_repair(addr, count) ||
         !prv_program(addr, in, count))) {
      prv_release();
      return -EIO;
    }

    in += count;
    addr += count;
    len -= count;
  }
  prv_release();
  return 0;
}

static int prv_op_erase(const struct pbl_flash *flash, uint32_t addr, uint32_t size) {
  (void)flash;
  uint8_t cmd;

  if (size == N25Q_SECTOR_SIZE) {
    cmd = CMD_ERASE_SECTOR;
  } else if (size == N25Q_SUBSECTOR_SIZE) {
    cmd = CMD_ERASE_SUBSECTOR;
  } else {
    return -EINVAL;
  }
  if ((addr % size) != 0U) {
    return -EINVAL;
  }

  int ret = 0;
  prv_use();
  if (prv_read_reg(CMD_READ_STATUS_REG) & STATUS_WRITE_IN_PROGRESS) {
    ret = -EBUSY;
  } else if (prv_read_reg(CMD_READ_FLAG_STATUS_REG) &
             (FLAG_ERASE_SUSPENDED | FLAG_PROGRAM_SUSPENDED)) {
    // Cannot start an erase while another operation is suspended.
    ret = -EPERM;
  } else {
    prv_cmd(CMD_CLEAR_FLAG_STATUS_REG);
    prv_cmd(CMD_WRITE_ENABLE);
    prv_select();
    prv_xfer(cmd);
    prv_send_addr(addr);
    prv_deselect();
  }
  prv_release();
  return ret;
}

static int prv_op_erase_status(const struct pbl_flash *flash) {
  (void)flash;
  return prv_status(FLAG_ERASE_SUSPENDED, FLAG_ERASE_ERROR);
}

static int prv_op_erase_suspend(const struct pbl_flash *flash) {
  (void)flash;
  int ret;

  prv_use();
  if (!(prv_read_reg(CMD_READ_STATUS_REG) & STATUS_WRITE_IN_PROGRESS)) {
    // Nothing running: it finished before we got here.
    ret = 1;
  } else {
    prv_cmd(CMD_SUSPEND);
    prv_wait_ready();
    ret = (prv_read_reg(CMD_READ_FLAG_STATUS_REG) & FLAG_ERASE_SUSPENDED) ? 0 : 1;
  }
  prv_release();
  return ret;
}

static int prv_op_erase_resume(const struct pbl_flash *flash) {
  (void)flash;
  int ret = -EPERM;

  prv_use();
  if (prv_read_reg(CMD_READ_FLAG_STATUS_REG) & FLAG_ERASE_SUSPENDED) {
    prv_cmd(CMD_RESUME);
    ret = 0;
  }
  prv_release();
  return ret;
}

// Deep power-down while the MCU stops, with interrupts off.
static void prv_op_power_down(const struct pbl_flash *flash, pbl_flash_pm_fn_t fn, void *arg) {
  (void)flash;
  bool slept = false;

  if (s_num_flash_uses == 0 && !s_deep_sleep) {
    prv_use();
    if (!(prv_read_reg(CMD_READ_STATUS_REG) & STATUS_WRITE_IN_PROGRESS)) {
      prv_cmd(CMD_DEEP_SLEEP);
      s_deep_sleep = true;
      slept = true;
    }
    prv_release();
  }

  fn(arg);

  if (slept) {
    prv_use();
    prv_wake();
    prv_release();
  }
}

static void prv_op_stop(const struct pbl_flash *flash) {
  (void)flash;
  // The stock bootloader expects the flash awake and idle
  prv_use();
  prv_wake();
  prv_wait_ready();
  prv_release();
}

const struct pbl_flash_ops pbl_flash_n25q_ops = {
  .init = prv_op_init,
  .read = prv_op_read,
  .write = prv_op_write,
  .erase = prv_op_erase,
  .erase_status = prv_op_erase_status,
  .erase_suspend = prv_op_erase_suspend,
  .erase_resume = prv_op_erase_resume,
  .power_down = prv_op_power_down,
  .stop = prv_op_stop,
};
