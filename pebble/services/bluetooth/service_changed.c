/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>

#include <pbl/bluetooth/prf_store.h>
#include <pbl/bluetooth/responsiveness.h>
#include <pbl/crc/crc.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/settings/settings.h>

#include <host/ble_gap.h>
#include <host/ble_gatt.h>
#include <host/ble_hs.h>
#include <host/ble_uuid.h>
#include <os/endian.h>
#include <pebble/services/bluetooth/service_changed.h>
#include <services/gatt/ble_svc_gatt.h>
#include <system/reboot_reason.h>

PBL_LOG_MODULE_DECLARE(service_bluetooth, CONFIG_SERVICE_BLUETOOTH_LOG_LEVEL);

// A phone that paired with the stock firmware keeps its attribute cache, even when it pairs again:
// Android drops it only on unbonding or on Service Changed. Phone apps keep the attributes they
// found at connect for the whole link, so drop the link a little after Service Changed: the
// reconnect uses ours.
#define RECONNECT_MS 1000
// After an update the phone rediscovers every handle while the watch discovers the phone's: give
// it time to finish, or a cut-short rediscovery leaves it with a mix of the old layout and ours.
#define UPDATE_RECONNECT_MS 10000
// While the link is kept fast (an install, and a while after it), put the reconnect off so it
// does not cut a transfer short; up to 2 minutes.
#define DEFER_MS  2000
#define DEFER_MAX 60

// An update from this firmware to one with the same attribute layout leaves the phone's cache
// right: no Service Changed, no reconnect. The layout is noted just before rebooting into the
// update and taken at the first encrypted link after the next boot, whatever its reason. Anything
// else (a factory reset, an install from the stock recovery, another layout) indicates.
#define LAYOUT_FILE      "/bt_svc_layout"
#define LAYOUT_FILE_SIZE 128
static const uint8_t LAYOUT_KEY = 1;

// NimBLE's, declared only in its private headers.
void ble_gatts_lcl_svc_foreach(ble_gatt_svc_foreach_fn cb, void *arg);

static struct ble_gap_event_listener s_listener;

static void prv_reconnect_work(struct pbl_work *work);

// Guards the link to drop.
static PBL_MUTEX_DEFINE(s_lock);
static PBL_DELAYED_WORK_DEFINE(s_reconnect, prv_reconnect_work);
static uint16_t s_reconnect_conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t s_defers;

// Once per phone and boot, so the rediscovery after the reconnect does not start another round.
static bool s_update_sent;
static ble_addr_t s_update_peer;

static void prv_reconnect_work(struct pbl_work *work) {
  uint16_t conn_handle;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  conn_handle = s_reconnect_conn;
  if (conn_handle != BLE_HS_CONN_HANDLE_NONE && s_defers < DEFER_MAX &&
      pbl_bt_responsiveness_get(conn_handle) == PBL_BT_RESPONSE_TIME_MIN) {
    s_defers++;
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &s_reconnect, PBL_MSEC(DEFER_MS));
    conn_handle = BLE_HS_CONN_HANDLE_NONE;
  } else {
    s_reconnect_conn = BLE_HS_CONN_HANDLE_NONE;
  }
  pbl_mutex_unlock(&s_lock);

  if (conn_handle != BLE_HS_CONN_HANDLE_NONE) {
    PBL_LOG_DBG("Service Changed: dropping the link for the phone to reconnect");
    (void)ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
  }
}

static void prv_schedule_reconnect(uint16_t conn_handle, uint32_t delay_ms) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_reconnect_conn = conn_handle;
  s_defers = 0;
  (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &s_reconnect, PBL_MSEC(delay_ms));
  pbl_mutex_unlock(&s_lock);
}

static int prv_find_val_handle(uint16_t *val_handle) {
  const ble_uuid16_t svc_uuid = BLE_UUID16_INIT(BLE_GATT_SVC_UUID16);
  const ble_uuid16_t chr_uuid = BLE_UUID16_INIT(BLE_SVC_GATT_CHR_SERVICE_CHANGED_UUID16);

  return ble_gatts_find_chr(&svc_uuid.u, &chr_uuid.u, nullptr, val_handle);
}

static void prv_layout_hash_uuid(uint32_t *crc, const ble_uuid_t *uuid) {
  *crc = pbl_crc32(*crc, &uuid->type, sizeof(uuid->type));
  switch (uuid->type) {
    case BLE_UUID_TYPE_16:
      *crc = pbl_crc32(*crc, &BLE_UUID16(uuid)->value, sizeof(BLE_UUID16(uuid)->value));
      break;
    case BLE_UUID_TYPE_32:
      *crc = pbl_crc32(*crc, &BLE_UUID32(uuid)->value, sizeof(BLE_UUID32(uuid)->value));
      break;
    default:
      *crc = pbl_crc32(*crc, BLE_UUID128(uuid)->value, sizeof(BLE_UUID128(uuid)->value));
      break;
  }
}

static void prv_layout_hash_svc(const struct ble_gatt_svc_def *svc, uint16_t handle,
                                uint16_t end_group_handle, void *arg) {
  uint32_t *crc = arg;
  const uint16_t range[2] = {handle, end_group_handle};

  *crc = pbl_crc32(*crc, &svc->type, sizeof(svc->type));
  *crc = pbl_crc32(*crc, range, sizeof(range));
  prv_layout_hash_uuid(crc, svc->uuid);
  for (const struct ble_gatt_chr_def *chr = svc->characteristics; chr && chr->uuid; chr++) {
    prv_layout_hash_uuid(crc, chr->uuid);
    *crc = pbl_crc32(*crc, &chr->flags, sizeof(chr->flags));
    for (const struct ble_gatt_dsc_def *dsc = chr->descriptors; dsc && dsc->uuid; dsc++) {
      prv_layout_hash_uuid(crc, dsc->uuid);
      *crc = pbl_crc32(*crc, &dsc->att_flags, sizeof(dsc->att_flags));
    }
  }
}

static uint32_t prv_layout_hash(void) {
  uint32_t crc = 0;

  ble_gatts_lcl_svc_foreach(prv_layout_hash_svc, &crc);
  return crc;
}

void bt_service_changed_note_layout(void) {
  const uint32_t hash = prv_layout_hash();
  struct pbl_settings_file file = {};

  if (pbl_settings_open(&file, LAYOUT_FILE, LAYOUT_FILE_SIZE) != 0) {
    return;
  }
  (void)pbl_settings_set(&file, &LAYOUT_KEY, sizeof(LAYOUT_KEY), &hash, sizeof(hash));
  pbl_settings_close(&file);
}

//! True if the phone may hold another attribute layout than ours. Computed once per boot.
static bool prv_layout_may_have_changed(void) {
  static bool s_checked;
  static bool s_changed;
  uint32_t noted = 0;
  bool have_noted = false;
  struct pbl_settings_file file = {};

  if (s_checked) {
    return s_changed;
  }
  s_checked = true;

  if (pbl_settings_open(&file, LAYOUT_FILE, LAYOUT_FILE_SIZE) == 0) {
    have_noted =
        pbl_settings_get(&file, &LAYOUT_KEY, sizeof(LAYOUT_KEY), &noted, sizeof(noted)) == 0;
    (void)pbl_settings_delete(&file, &LAYOUT_KEY, sizeof(LAYOUT_KEY));
    pbl_settings_close(&file);
  }

  s_changed = reboot_reason_get_last_reboot_reason() == RebootReasonCode_SoftwareUpdate &&
              !(have_noted && noted == prv_layout_hash());
#if defined(CONFIG_BT_PRF_STORE_IMPORT_STOCK) || defined(CONFIG_BT_PRF_STORE_IMPORT_STOCK_V2)
  // An imported stock bonding has the stock firmware's cache and no subscriptions.
  s_changed = s_changed || pbl_bt_prf_store_imported_stock();
#endif
  PBL_LOG_INFO("Service Changed after update: %s", s_changed ? "needed" : "layout unchanged");
  return s_changed;
}

// After a firmware update the phone may hold the cache of another attribute layout, and it does
// not enable Service Changed again on a bonded link, so indicate on the first encrypted link.
static void prv_handle_enc_change(const struct ble_gap_event *event) {
  const uint16_t conn_handle = event->enc_change.conn_handle;
  struct ble_gap_conn_desc desc;
  uint16_t val_handle;
  uint8_t range[4];
  struct os_mbuf *om;
  int rc;

  if (ble_gap_conn_find(conn_handle, &desc) != 0 || !desc.sec_state.encrypted ||
      !desc.sec_state.bonded || !prv_layout_may_have_changed() ||
      (s_update_sent && ble_addr_cmp(&desc.peer_id_addr, &s_update_peer) == 0) ||
      prv_find_val_handle(&val_handle) != 0) {
    return;
  }

  // Indicate without a stored subscription: every handle changed.
  put_le16(&range[0], 0x0001);
  put_le16(&range[2], 0xFFFF);
  om = ble_hs_mbuf_from_flat(range, sizeof(range));
  if (om == nullptr) {
    return;
  }
  rc = ble_gatts_indicate_custom(conn_handle, val_handle, om);
  if (rc != 0) {
    PBL_LOG_ERR("Service Changed: indicate failed: 0x%04x", (uint16_t)rc);
    return;
  }
  PBL_LOG_INFO("Service Changed: indicated after update, reconnecting");
  s_update_sent = true;
  s_update_peer = desc.peer_id_addr;

  prv_schedule_reconnect(conn_handle, UPDATE_RECONNECT_MS);
}

// A phone enables Service Changed right after pairing. It may still hold the attribute cache of
// another firmware (the stock recovery it paired with), so tell it every handle changed and it
// rediscovers ours. Only on an encrypted link: iOS subscribes before pairing, and the reconnect
// would cut its pairing short.
static void prv_handle_subscribe(const struct ble_gap_event *event) {
  struct ble_gap_conn_desc desc;
  uint16_t val_handle;

  if (event->subscribe.reason != BLE_GAP_SUBSCRIBE_REASON_WRITE || !event->subscribe.cur_indicate ||
      event->subscribe.prev_indicate ||
      ble_gap_conn_find(event->subscribe.conn_handle, &desc) != 0 || !desc.sec_state.encrypted ||
      prv_find_val_handle(&val_handle) != 0 || event->subscribe.attr_handle != val_handle) {
    return;
  }

  PBL_LOG_DBG("Service Changed: indicated after pairing, reconnecting");
  ble_svc_gatt_changed(0x0001, 0xFFFF);
  prv_schedule_reconnect(event->subscribe.conn_handle, RECONNECT_MS);
}

// A drop not to be done on a handle the controller may give to the next link.
static void prv_handle_disconnect(const struct ble_gap_event *event) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (event->disconnect.conn.conn_handle == s_reconnect_conn) {
    s_reconnect_conn = BLE_HS_CONN_HANDLE_NONE;
    (void)pbl_delayed_work_cancel(&s_reconnect);
  }
  pbl_mutex_unlock(&s_lock);
}

static int prv_gap_event(struct ble_gap_event *event, void *arg) {
  switch (event->type) {
    case BLE_GAP_EVENT_ENC_CHANGE:
      prv_handle_enc_change(event);
      break;
    case BLE_GAP_EVENT_SUBSCRIBE:
      prv_handle_subscribe(event);
      break;
    case BLE_GAP_EVENT_DISCONNECT:
      prv_handle_disconnect(event);
      break;
    default:
      break;
  }

  return 0;
}

void bt_service_changed_init(void) {
  // Listeners outlive the stack: a second registration is refused.
  (void)ble_gap_event_listener_register(&s_listener, prv_gap_event, nullptr);
}
