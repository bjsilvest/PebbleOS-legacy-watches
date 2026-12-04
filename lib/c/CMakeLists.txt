# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(
  assert.c
  syscalls.c
)
if(CONFIG_LIBC_SMALL_STRING)
  pbl_library_sources(string_small.c)
  # Outside LTO, and keep GCC from turning the loops back into calls.
  set_source_files_properties(string_small.c PROPERTIES COMPILE_OPTIONS
    "-fno-lto;-fno-builtin;-fno-tree-loop-distribute-patterns")
endif()
if(CONFIG_LIBC_NEWLIB_NANO)
  add_subdirectory(newlib)
endif()
