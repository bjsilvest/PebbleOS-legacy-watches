# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources_ifdef(CONFIG_HRM_GH3X2X gh3x2x.c)
pbl_library_sources_ifdef(CONFIG_HRM_AS7000 as7000.c)
pbl_library_sources_ifdef(CONFIG_HRM_QEMU qemu.c)
