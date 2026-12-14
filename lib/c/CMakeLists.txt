# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(
  assert.c
  libutil.c
  syscalls.c
)
if(CONFIG_LIBC_SMALL_STRING)
  pbl_library_sources(string_small.c)
  # Outside LTO, and keep GCC from turning the loops back into calls.
  set_source_files_properties(string_small.c PROPERTIES COMPILE_OPTIONS
    "-fno-lto;-fno-builtin;-fno-tree-loop-distribute-patterns")
endif()
pbl_library_sources_ifdef(CONFIG_LIBC_NEWLIB lock.c)
pbl_library_sources_ifdef(CONFIG_LIBC_NEWLIB_NANO lock.c)
pbl_library_sources_ifdef(CONFIG_LIBC_PICOLIBC lock.c)
if(CONFIG_LIBC_NEWLIB OR CONFIG_LIBC_NEWLIB_NANO)
  add_subdirectory(newlib)
endif()
