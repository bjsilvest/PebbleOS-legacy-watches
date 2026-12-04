/*
 * SPDX-FileCopyrightText: 2026 Brian Silvestri
 * SPDX-License-Identifier: Apache-2.0
 */

    /* The system resources' version, patched in after the link (CONFIG_APP_OVERLAYS). */
    .sysres_version : {
        KEEP(*(.sysres_version))
    } >FLASH
