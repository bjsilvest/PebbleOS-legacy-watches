/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef CONFIG_XIP
    /* Copied to RAM with the image, so it stays next to the code. */
    .kernel_data : ALIGN(32) {
        __data_start = .; /* This is used by the startup in order to initialize the .data section */

        *(.data)
        *(.data.*)

        . = ALIGN(8);
        __data_end = .;
    } >RAM
    __data_load_start = LOADADDR(.kernel_data);
#endif

#if CONFIG_CCM_SIZE
    /* The main thread's stack stays in SRAM, which has room for it: the kernel heap in CCM needs
       the 4 KB for album art (16 KB on spalding). Matched by name before .ccm_bss takes the other
       thread stacks. */
    .kernel_sram_kstack (NOLOAD) : ALIGN(8) {
        *(.bss.kstack.s_main_stack)
    } >RAM

    /* Zeroed data that is never a DMA target, moved out of the scarce SRAM.
       Must come before the generic .bss rules below, which would take it. */
    .ccm_bss (NOLOAD) : ALIGN(8) {
        __ccm_bss_start = .;

        /* Thread stacks (PBL_THREAD_STACK_DEFINE), as the kernel stacks were. */
        *(.bss.kstack.*)

        /* NimBLE, but for buffer pools left in SRAM for a larger kernel heap here (the thread
           stacks take much of CCM since 4.47). */
#if defined(CONFIG_BOARD_SPALDING)
        EXCLUDE_FILE(*transport.c.obj *os_msys.c.obj) *nimble.dir*(.bss .bss.* COMMON)
#else
        EXCLUDE_FILE(*transport.c.obj) *nimble.dir*(.bss .bss.* COMMON)
#endif
        /* Its port, bond store and HCI transport, built on their own since 4.48. The transport's
           UART RX DMA buffer, only there with the DA1468X, must stay in SRAM. */
        *third_party__nimble__port.dir*(.bss .bss.* COMMON)
        *third_party__nimble__store.dir*(.bss .bss.* COMMON)
#ifndef CONFIG_BT_CONTROLLER_DA1468X
        *third_party__nimble__transport.dir*(.bss .bss.* COMMON)
#endif
        /* The app mic stream's state and encoded frame. */
        *services__mic_stream.dir*(.bss .bss.*)
        /* Kernel-only state that pushed SRAM over in v4.48, and on spalding already in v4.42. */
        *subsys__analytics.dir*(.bss .bss.*)
        *services__music.dir*(.bss .bss.*)
#ifdef CONFIG_BOARD_SPALDING
        *services__activity.dir*(.bss .bss.*)
        *do_not_disturb.c.obj(.bss .bss.*)
        *kernel_ui.c.obj(.bss .bss.*)
#endif
#ifdef CONFIG_PULSE_EVERYWHERE
        /* Only without PULSE's buffers is there room for it in SRAM. */
        *task_timer.c.obj(.bss .bss.*)
#endif

        . = ALIGN(8);
        __ccm_bss_end = .;
    } >CCM
#endif

    .kernel_ro_bss (NOLOAD) : {
        __bss_start = .; /* This is used by the startup in order to initialize the .bss section */

#ifdef CONFIG_USERSPACE
        . = ALIGN(__unpriv_ro_bss_size__);
#endif
        __unpriv_ro_bss_start__ = .;

        *:lib_a-timelocal.o(.bss.*)
        *:lib_a-tzvars.o(.bss.*)

        *(.kernel_unpriv_ro_bss)

#ifdef CONFIG_USERSPACE
        . = __unpriv_ro_bss_start__ + __unpriv_ro_bss_size__;
#endif
    } >RAM

    .kernel_bss (NOLOAD) : {
        *(.freertos_privileged_data)

        *(.bss)
        *(.bss.*)

        *(COMMON)

        __bss_end = .;
    } >RAM

#ifdef CONFIG_XIP
    /* After the bss: the read-only bss below is aligned to its (2K) size, and
       in front of it .data would leave that alignment gap unused. */
    .kernel_data : ALIGN(32) {
        __data_start = .; /* This is used by the startup in order to initialize the .data section */

        *(.data)
        *(.data.*)

        . = ALIGN(8);
        __data_end = .;
#ifdef CONFIG_COMPRESSED_DATA
    } >RAM

    /* The deflated .kernel_data, written in after the link
       (tools/cmake/firmware.py compress-data). */
    .kernel_data_z : {
        __data_z_start = .;
        BYTE(0)
        . = __data_z_start + CONFIG_COMPRESSED_DATA_RESERVE;
        __data_z_end = .;
    } >FLASH
#else
    } >RAM AT>FLASH
    __data_load_start = LOADADDR(.kernel_data);
#endif
#endif

    .stack (NOLOAD) : {
        . = ALIGN(CONFIG_KERNEL_STACK_ALIGN);
        __isr_stack_start__ = .;

        . = . + CONFIG_KERNEL_STACK_GUARD_SIZE + CONFIG_KERNEL_ISR_STACK_SIZE;

        _estack = .;
    } >REGION_ISR_STACK

    /* The heap gets whatever is left. Keep the section empty so the memory
       usage report shows static usage only. */
    .kernel_heap (NOLOAD) : {
        _heap_start = .;
    } >REGION_KERNEL_HEAP
    _heap_end = __kernel_heap_end__;
    ASSERT(_heap_start <= _heap_end, "Kernel RAM overflows into the RAM reserved after it")
#if CONFIG_CCM_SIZE
    /* The heap is not the last thing in SRAM here, so check what is. */
    ASSERT(__bss_end <= __kernel_ram_end__, "Kernel SRAM overflows into the RAM reserved after it")
#if !CONFIG_ISR_STACK_CCM
    ASSERT(_estack <= __kernel_ram_end__, "Kernel SRAM overflows into the RAM reserved after it")
#endif
#endif
