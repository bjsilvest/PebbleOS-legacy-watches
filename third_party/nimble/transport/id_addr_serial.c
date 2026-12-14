/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl/bluetooth/id_addr.h>
#include <pbl/util/hash.h>
#include <pbl/util/string.h>

#include <mfg/mfg_serials.h>

// Used when the derived address is all zeros or all ones. Already random static.
static const uint8_t s_fallback_addr[6] = {0x3c, 0x08, 0x55, 0xaf, 0xd3, 0xc4};

int pbl_bt_id_addr_get(ble_addr_t *addr) {
  // Same derivation as the legacy firmware, so the address never changes.
  const char *serial = mfg_get_serial_number();
  const uint32_t len = strlen(serial);
  const uint32_t serial_hash = hash((const uint8_t *)serial, len);
  char reversed[len + 1];

  strncpy(reversed, serial, sizeof(reversed));
  string_reverse(reversed);
  const uint32_t reverse_hash = hash((const uint8_t *)reversed, len);
  const uint16_t a = (uint16_t)reverse_hash;
  const uint32_t b = serial_hash ^ reverse_hash;

  addr->type = BLE_ADDR_RANDOM;
  addr->val[0] = a;
  addr->val[1] = a >> 8;
  addr->val[2] = b;
  addr->val[3] = b >> 8;
  addr->val[4] = b >> 16;
  addr->val[5] = (b >> 24) | 0xc0;

  static const uint8_t zero_addr[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0xc0};
  static const uint8_t one_addr[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  if (memcmp(addr->val, zero_addr, sizeof(zero_addr)) == 0 ||
      memcmp(addr->val, one_addr, sizeof(one_addr)) == 0) {
    memcpy(addr->val, s_fallback_addr, sizeof(s_fallback_addr));
  }

  return 0;
}
