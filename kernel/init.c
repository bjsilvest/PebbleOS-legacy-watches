/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "kernel.h"

#include <stdint.h>
#include <string.h>

#include <pbl/console/console.h>
#include <pbl/device.h>
#include <pbl/kernel/init.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/print.h>
#include <pbl/logging/backend.h>
#include <pbl/logging/logging.h>
#include <pbl/task_wdt/task_wdt.h>
#include <pbl/version.h>

static struct pbl_thread s_main_thread;
PBL_THREAD_STACK_DEFINE(s_main_stack, CONFIG_KERNEL_MAIN_STACK_SIZE);

static void prv_main_entry(void *arg) {
  int (*entry)(void) = arg;

#ifdef CONFIG_LOG
  pbl_log_init();
#endif
#ifdef CONFIG_TASK_WDT
  pbl_task_wdt_init();
#endif
  (void)pbl_device_init_all();

  entry();
}

void kernel_init(int (*entry)(void)) {
#ifdef CONFIG_MPU
  mpu_init();
#endif
  arch_early_init();
  pbl_soc_early_init();
  pbl_irq_init();
  pbl_malloc_init();
#ifdef CONFIG_CONSOLE
  pbl_console_early_init();
#endif

  pbl_print("*** Booting PebbleOS %s ***\n", PBL_VERSION_TAG);

  const struct pbl_thread_attr attr = {
    .name = "KernelMain",
    .entry = prv_main_entry,
    .arg = (void *)entry,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = s_main_stack,
    .stack_size = sizeof(s_main_stack),
  };
  PBL_ASSERTN(pbl_thread_create(&s_main_thread, &attr) == 0);
  sys_workq_init();

  pbl_kernel_start();
}

#ifndef CONFIG_ARCH_POSIX
#ifdef CONFIG_COMPRESSED_DATA
#include <uzlib.h>

extern uint8_t __data_z_start[];
extern uint8_t __data_z_end[];
extern uint8_t _heap_start[];
#else
extern uint8_t __data_load_start[];
#endif
extern uint8_t __data_start[];
extern uint8_t __data_end[];
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];
#ifdef CONFIG_KERNEL_NOCACHE
extern uint8_t __nocache_start[];
extern uint8_t __nocache_end[];
#endif
#if CONFIG_CCM_SIZE
extern uint8_t __ccm_bss_start[];
extern uint8_t __ccm_bss_end[];
#endif

#ifdef CONFIG_RAMFUNC
extern uint8_t __ramfunc_load_start[];
extern uint8_t __ramfunc_start[];
extern uint8_t __ramfunc_end[];
#endif

extern int main(void);

#ifdef CONFIG_COMPRESSED_DATA
//! The decoder's state goes where the heap will be; nothing uses it yet.
static void prv_inflate_data(void) {
  struct uzlib_uncomp *d = (struct uzlib_uncomp *)_heap_start;

  // No dictionary: back references read the output itself.
  uzlib_uncompress_init(d, nullptr, 0);
  d->source = __data_z_start;
  d->source_limit = __data_z_end;
  d->source_read_cb = nullptr;
  d->dest_start = __data_start;
  d->dest = __data_start;
  d->dest_limit = __data_end;
  uzlib_uncompress(d);
}
#endif

void kernel_prep_c(void) {
#ifdef CONFIG_XIP
#ifdef CONFIG_COMPRESSED_DATA
  prv_inflate_data();
#else
  memcpy(__data_start, __data_load_start, __data_end - __data_start);
#endif
#ifdef CONFIG_RAMFUNC
  memcpy(__ramfunc_start, __ramfunc_load_start, __ramfunc_end - __ramfunc_start);
#endif
#endif
  memset(__bss_start, 0, __bss_end - __bss_start);
#ifdef CONFIG_KERNEL_NOCACHE
  memset(__nocache_start, 0, __nocache_end - __nocache_start);
#endif
#if CONFIG_CCM_SIZE
  memset(__ccm_bss_start, 0, __ccm_bss_end - __ccm_bss_start);
#endif

  kernel_init(main);
}
#endif
