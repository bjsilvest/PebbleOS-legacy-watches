/*
 * SPDX-FileCopyrightText: 2026 Brian Silvestri
 * SPDX-License-Identifier: Apache-2.0
 */

    /*
     * System apps that run from app RAM (CONFIG_APP_OVERLAYS). They are
     * linked where the app manager loads a system app's code: past the stack
     * guard and the 4 KiB system app stack at the bottom of the app segment
     * (app_manager.c; the loader checks the address). Never loaded with the
     * firmware: the build extracts each one into a system resource.
     */
    __app_overlay_vma = __APP_RAM__ + CONFIG_KERNEL_STACK_GUARD_SIZE + 4096 -
                        CONFIG_KERNEL_USER_STACK_GUARD_SIZE;
#include <app-overlay-sections.ld>
