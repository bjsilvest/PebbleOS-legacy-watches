/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <process_management/pebble_process_md.h>

const PebbleProcessMd *send_text_app_get_info();

//! The app's metadata, whether or not the phone supports the app.
const PebbleProcessMd *send_text_app_get_md(void);

//! The app's entry point, for its metadata.
void send_text_app_main(void);
