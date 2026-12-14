/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

/**
 * @defgroup services_bluetooth_service_changed Service Changed
 * @ingroup services_bluetooth
 * @brief Service Changed for our own attributes, with a reconnect, for watches that share the
 * filesystem with the stock firmware: their phones keep the attribute cache of another firmware.
 *
 * Indicated when a phone subscribes after pairing, and on the first encrypted link after an update
 * that changed the attribute layout or after importing the stock pairing. The link is dropped a
 * little later, as phone apps keep the attributes they found at connect.
 * @{
 */

/** @brief Start with the stack. */
void bt_service_changed_init(void);

/**
 * @brief Note the attribute layout before rebooting into an update, so the next boot can tell
 * whether the phone's cache still matches.
 */
void bt_service_changed_note_layout(void);

/** @} */
