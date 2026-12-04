# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

set(excl)
if(CONFIG_RECOVERY_FW)
  list(APPEND excl
    resource_storage_file.c
    resource_unpack.c
  )
endif()
if(NOT CONFIG_APP_OVERLAYS)
  list(APPEND excl resource_version.c)
endif()
pbl_library()
file(GLOB sources CONFIGURE_DEPENDS *.c)
pbl_filter_sources(sources EXCLUDE ${excl})
pbl_library_sources(${sources})
if(CONFIG_APP_OVERLAYS)
  set_property(SOURCE resource_version.c TARGET_DIRECTORY ${PBL_CURRENT_LIBRARY}
    APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
  pbl_linker_sources(rom-start sysres_version.ld)
endif()
