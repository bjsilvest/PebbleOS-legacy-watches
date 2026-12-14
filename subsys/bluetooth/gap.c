/* SPDX-FileCopyrightText: 2025 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "pairability_priv.h"
#include "pairing_confirm_priv.h"

#include <stdio.h>
#include <string.h>

#include <pbl/bluetooth/bond.h>
#include <pbl/bluetooth/clients/gap.h>
#include <pbl/bluetooth/gap.h>
#include <pbl/bluetooth/pairing_confirm.h>
#include <pbl/drivers/rng.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>

#include <host/ble_gap.h>
#include <host/ble_hs.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

PBL_ITERABLE_SECTION_DECLARE(const struct pbl_bt_pairing_listener, bt_pairing);

/* Bonded peers may always pair again: the user confirms the new keys on the watch. */
#define REPAIR_ALWAYS \
  (MYNEWT_VAL(BLE_SM_SC_ONLY) && (MYNEWT_VAL(BLE_SM_IO_CAP) == BLE_HS_IO_DISPLAY_YESNO))

static char s_peer_name[PBL_BT_DEVICE_NAME_BUFFER_SIZE];
static uint16_t s_pairing_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static struct ble_gap_event_listener s_pairing_listener;

#ifdef CONFIG_BT_CONTROLLER_DIAGNOSTICS
/* How far the last pairing got, and the status codes it ended with. */
static struct {
  uint8_t requests;
  uint8_t passkeys;
  uint8_t passkey_action;
  uint16_t pairing_status;
  uint16_t enc_status;
  uint16_t disconnect_reason;
} s_pair_trace;
static char s_pair_trace_str[32];

const char *pbl_bt_gap_pairing_trace(void) {
  snprintf(s_pair_trace_str, sizeof(s_pair_trace_str), "r%uk%ua%u p%03x e%03x d%03x",
           PBL_MIN((unsigned)s_pair_trace.requests, 9U),
           PBL_MIN((unsigned)s_pair_trace.passkeys, 9U), (unsigned)s_pair_trace.passkey_action,
           (unsigned)s_pair_trace.pairing_status, (unsigned)s_pair_trace.enc_status,
           (unsigned)s_pair_trace.disconnect_reason);
  return s_pair_trace_str;
}

static void prv_trace(const struct ble_gap_event *event) {
  switch (event->type) {
    case BLE_GAP_EVENT_PAIRING_REQUEST:
      if (s_pair_trace.requests < UINT8_MAX) {
        s_pair_trace.requests++;
      }
      break;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
      if (s_pair_trace.passkeys < UINT8_MAX) {
        s_pair_trace.passkeys++;
      }
      s_pair_trace.passkey_action = event->passkey.params.action;
      break;
    case BLE_GAP_EVENT_PAIRING_COMPLETE:
      s_pair_trace.pairing_status = event->pairing_complete.status;
      break;
    case BLE_GAP_EVENT_ENC_CHANGE:
      s_pair_trace.enc_status = event->enc_change.status;
      break;
    case BLE_GAP_EVENT_DISCONNECT:
      s_pair_trace.disconnect_reason = event->disconnect.reason;
      break;
    default:
      break;
  }
}
#endif

static bool prv_is_bonded(const struct ble_gap_conn_desc *desc) {
  return pbl_bt_bond_get(&desc->peer_id_addr, nullptr) == 0;
}

static void prv_peer_name_cb(uint16_t conn_handle, const char *name) {
  strncpy(s_peer_name, name, sizeof(s_peer_name) - 1);
}

static void prv_handle_connect(const struct ble_gap_event *event) {
  struct ble_gap_conn_desc desc;

  if (event->connect.status != 0 || ble_gap_conn_find(event->connect.conn_handle, &desc) != 0) {
    return;
  }

  /* A peer with no bond is to pair: its name is shown when confirming. */
  memset(s_peer_name, 0, sizeof(s_peer_name));
  if (!prv_is_bonded(&desc)) {
    pbl_bt_gapc_read_name(event->connect.conn_handle, prv_peer_name_cb);
  }
}

static void prv_end_pairing(uint16_t conn_handle, bool success) {
  if (conn_handle != s_pairing_conn_handle) {
    return;
  }

  s_pairing_conn_handle = BLE_HS_CONN_HANDLE_NONE;
  pairing_confirm_set_display_conn(BLE_HS_CONN_HANDLE_NONE);
  PBL_ITERABLE_SECTION_FOREACH(const struct pbl_bt_pairing_listener, bt_pairing, listener) {
    if (listener->completed != nullptr) {
      listener->completed(conn_handle, success);
    }
  }
}

/* A link dropped while pairing raises no pairing complete event. */
static int prv_pairing_gap_event(struct ble_gap_event *event, void *arg) {
  if (event->type == BLE_GAP_EVENT_DISCONNECT) {
    prv_end_pairing(event->disconnect.conn.conn_handle, false);
  }

  return 0;
}

/* Legacy passkey entry: NimBLE takes a passkey the phone's user types. */
static int prv_give_passkey(uint16_t conn_handle, uint32_t *passkey) {
  struct ble_sm_io io = {
    .action = BLE_SM_IOACT_DISP,
  };
  uint32_t random;
  int rc;

  rc = pbl_rng_read(RNG, &random, sizeof(random));
  if (rc != 0) {
    PBL_LOG_ERR("Could not draw a passkey (%d)", rc);
    return rc;
  }

  io.passkey = random % 1000000U;
  rc = ble_sm_inject_io(conn_handle, &io);
  if (rc != 0) {
    PBL_LOG_ERR("Could not give the passkey (0x%04x)", (uint16_t)rc);
    return rc;
  }

  *passkey = io.passkey;
  return 0;
}

static void prv_handle_passkey(const struct ble_gap_event *event) {
  const uint16_t conn_handle = event->passkey.conn_handle;
  uint32_t value;
  char passkey[7];

  switch (event->passkey.params.action) {
    case BLE_SM_IOACT_NUMCMP:
      value = event->passkey.params.numcmp;
      pairing_confirm_set_display_conn(BLE_HS_CONN_HANDLE_NONE);
      break;
    case BLE_SM_IOACT_DISP:
      if (prv_give_passkey(conn_handle, &value) != 0) {
        (void)ble_gap_terminate(conn_handle, BLE_ERR_AUTH_FAIL);
        return;
      }
      pairing_confirm_set_display_conn(conn_handle);
      break;
    default:
      /* No keyboard or out of band data to answer with. */
      PBL_LOG_WRN("Unsupported pairing action %u", (unsigned)event->passkey.params.action);
      (void)ble_gap_terminate(conn_handle, BLE_ERR_AUTH_FAIL);
      return;
  }

  /* Listeners run newest first: the pairing ends before anyone else handles the disconnection. */
  (void)ble_gap_event_listener_unregister(&s_pairing_listener);
  (void)ble_gap_event_listener_register(&s_pairing_listener, prv_pairing_gap_event, nullptr);

  snprintf(passkey, sizeof(passkey), "%06" PRIu32, value);
  s_pairing_conn_handle = conn_handle;
  PBL_ITERABLE_SECTION_FOREACH(const struct pbl_bt_pairing_listener, bt_pairing, listener) {
    if (listener->request != nullptr) {
      listener->request(event->passkey.conn_handle,
                        (s_peer_name[0] != '\0') ? s_peer_name : nullptr, passkey);
    }
  }
}

static int prv_handle_pairing_request(const struct ble_gap_event *event) {
  struct ble_gap_conn_desc desc;

  if (pbl_bt__pairability_is_enabled()) {
    return 0;
  }

  if (ble_gap_conn_find(event->pairing_request.conn_handle, &desc) != 0) {
    return BLE_SM_ERR_UNSPECIFIED;
  }

  if (!prv_is_bonded(&desc)) {
    PBL_LOG_INFO("Pairing request rejected: not pairable");
    return BLE_SM_ERR_PAIR_NOT_SUPP;
  }

#if REPAIR_ALWAYS
  /* Bonded peers are handled by the repeat pairing policy. */
  return 0;
#else
  /* An ignored request leaves the phone waiting out its SMP timeout, on every reconnect. */
  PBL_LOG_INFO("Pairing request from bonded peer rejected: not pairable");
  return BLE_SM_ERR_PAIR_NOT_SUPP;
#endif
}

static int prv_handle_repeat_pairing(const struct ble_gap_event *event) {
  struct ble_gap_conn_desc desc;
  int rc;

#if !REPAIR_ALWAYS
  /* Only while pairable, so a device claiming the phone's identity cannot replace its bond. */
  if (!pbl_bt__pairability_is_enabled()) {
    PBL_LOG_WRN("Repeat pairing ignored");
    return BLE_GAP_REPEAT_PAIRING_IGNORE;
  }
#endif

  rc = ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc);
  if (rc != 0) {
    return rc;
  }

  PBL_LOG_INFO("Repeat pairing: deleting stored peer keys and retrying");
  ble_store_util_delete_peer(&desc.peer_id_addr);

  return BLE_GAP_REPEAT_PAIRING_RETRY;
}

int pbl_bt_gap_event_handler(struct ble_gap_event *event, void *arg) {
#ifdef CONFIG_BT_CONTROLLER_DIAGNOSTICS
  prv_trace(event);
#endif

  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      prv_handle_connect(event);
      break;
    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
      *event->conn_update_req.self_params = *event->conn_update_req.peer_params;
      break;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
      prv_handle_passkey(event);
      break;
    case BLE_GAP_EVENT_PAIRING_COMPLETE:
      PBL_LOG_INFO("Pairing complete: status=0x%04x", (uint16_t)event->pairing_complete.status);
      prv_end_pairing(event->pairing_complete.conn_handle, event->pairing_complete.status == 0);
      break;
    case BLE_GAP_EVENT_PAIRING_REQUEST:
      return prv_handle_pairing_request(event);
    case BLE_GAP_EVENT_REPEAT_PAIRING:
      return prv_handle_repeat_pairing(event);
    default:
      break;
  }

  return 0;
}
