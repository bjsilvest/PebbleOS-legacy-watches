# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(
  flash.c
  flash_crc.c
)
pbl_library_sources_ifdef(CONFIG_FLASH_OTP otp.c)
pbl_library_sources_ifdef(CONFIG_FLASH_SPI_NOR gd25lq255e.c gd25q256e.c spi_nor.c)
pbl_library_sources_ifdef(CONFIG_FLASH_QEMU qemu.c)
pbl_library_sources_ifdef(CONFIG_FLASH_MX25U mx25u.c)
pbl_library_sources_ifdef(CONFIG_FLASH_S29VS s29vs.c)
pbl_library_sources_ifdef(CONFIG_FLASH_N25Q n25q.c)
pbl_library_sources_ifdef(CONFIG_FLASH_GUARD flash_guard.c)
pbl_library_sources_ifdef(CONFIG_FLASH_POSIX posix.c)
pbl_library_sources_ifdef(CONFIG_FLASH_SHELL shell.c)
