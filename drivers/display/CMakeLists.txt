# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(display.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_QEMU qemu.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SDL sdl/sdl.c)
pbl_host_sources_ifdef(CONFIG_DISPLAY_SDL sdl/bottom.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SF32LB_LCDC sf32lb/lcdc.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SF32LB57_LCDC sf32lb/sf32lb57_lcdc.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SF32LB57_LCDC_JDI sf32lb/sf32lb57_lcdc_jdi.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SF32LB57_LCDC_QSPI sf32lb/sf32lb57_lcdc_qspi.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_STM32_LTDC stm32/ltdc.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SHARP_MEMORY sharp_memory/sharp_memory.c)
pbl_library_sources_ifdef(CONFIG_DISPLAY_SHARP_LS013B7DH01_STM32 sharp_memory/sharp_ls013b7dh01_stm32.c)
if(CONFIG_DISPLAY_ICE40LP_STM32)
  if(CONFIG_BOARD_SPALDING)
    # iCE40UL1K, 180x180 round
    set(bitstream ${CMAKE_CURRENT_SOURCE_DIR}/ice40lp/spalding_framebuffer.fpga)
  else()
    set(bitstream ${CMAKE_CURRENT_SOURCE_DIR}/ice40lp/snowy_framebuffer.fpga)
  endif()
  # Embedded deflated: mostly zeros, it shrinks to under a quarter.
  set(deflated ${CMAKE_CURRENT_BINARY_DIR}/ice40lp_bitstream.deflate)
  add_custom_command(OUTPUT ${deflated}
    COMMAND ${Python3_EXECUTABLE} ${PBL_BASE}/tools/deflate_raw.py ${bitstream} ${deflated}
    DEPENDS ${bitstream} ${PBL_BASE}/tools/deflate_raw.py
    COMMENT "Deflating the FPGA bitstream")
  pbl_library_sources(ice40lp/ice40lp_stm32.c ice40lp/ice40lp_bitstream.c)
  set_source_files_properties(ice40lp/ice40lp_bitstream.c PROPERTIES
    OBJECT_DEPENDS ${deflated}
    COMPILE_DEFINITIONS "ICE40LP_BITSTREAM_PATH=\"${deflated}\"")
endif()
pbl_library_sources_ifdef(CONFIG_DISPLAY_SHELL shell.c)
