/* SPDX-FileCopyrightText: 2025 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "adv/adv.h"
#include "clients/op_queue.h"
#include "responsiveness.h"
#include "shell.h"
#include "store.h"

#include <errno.h>

#include <pbl/bluetooth/gatts.h>
#include <pbl/bluetooth/hci_uart.h>
#include <pbl/bluetooth/id_addr.h>
#include <pbl/bluetooth/init.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/types.h>
#include <pbl/logging/logging.h>
#include <pbl/task_wdt/task_wdt.h>

#include <host/ble_hs.h>
#include <host/ble_hs_stop.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_pebble.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

PBL_LOG_MODULE_DEFINE(bt, CONFIG_BT_LOG_LEVEL);

#define START_STOP_TIMEOUT_MS 10000U

#ifdef CONFIG_NIMBLE_HCI_UART_STM32
// Long enough for the transport to retry booting its controller; the wait
// feeds the caller's task watchdog.
#ifdef CONFIG_BT_CONTROLLER_CC2564
// The CC2564 is held off for seconds before each of its start attempts.
#define BT_HCI_UART_READY_TIMEOUT_MS 30000U
#else
// The DA1468x takes about 5 s for each of its 3 boot attempts that fails.
#define BT_HCI_UART_READY_TIMEOUT_MS 20000U
#endif
#endif

static PBL_SEM_DEFINE(s_host_started, 0, 1);
static PBL_SEM_DEFINE(s_host_stopped, 0, 1);
static struct ble_hs_stop_listener s_listener;

enum state {
  STATE_STOPPED,
  STATE_STARTING,
  STATE_STARTED,
  STATE_STOPPING,
};

// Starting and stopping run to completion or stop the system, so this follows the host's own
// state.
static enum state s_state = STATE_STOPPED;
// What setting the identity address up gave, when the host last synchronized.
static int s_addr_rc;

#define LL_MAX_TX_OCTETS  251
#define LL_MAX_TX_TIME_US 2120

static int prv_ensure_addr(void) {
#ifdef CONFIG_NIMBLE_ID_ADDR
  ble_addr_t addr;
  int rc;

#ifdef CONFIG_NIMBLE_ID_ADDR_PREFER_PUBLIC
  // NimBLE advertises from a random address whenever one is set, so set none
  // when the controller has a public address.
  if (ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, nullptr, nullptr) == 0) {
    return 0;
  }
#endif

  rc = pbl_bt_id_addr_get(&addr);
  if (rc == -ENOENT) {
    return ble_hs_util_ensure_addr(0);
  }
  if (rc != 0) {
    PBL_LOG_ERR("No identity address (%d)", rc);
    return BLE_HS_ENOADDR;
  }

  // A public one is programmed into the controller by its transport.
  if (addr.type == BLE_ADDR_RANDOM) {
    rc = ble_hs_id_set_rnd(addr.val);
    if (rc != 0) {
      return rc;
    }
  }
#endif

  return ble_hs_util_ensure_addr(0);
}

static void prv_sync_cb(void) {
  int rc;

  PBL_LOG_DBG("NimBLE host synchronized");

  // Controllers default to 27-byte LL PDUs when transmitting.
  rc = ble_gap_write_sugg_def_data_len(LL_MAX_TX_OCTETS, LL_MAX_TX_TIME_US);
  if (rc != 0) {
    PBL_LOG_WRN("Failed to set the default data length (0x%04x)", (uint16_t)rc);
  }

  // The host forgets a random address when it resets, so it is set each time.
  s_addr_rc = prv_ensure_addr();
  if (s_addr_rc != 0) {
    PBL_LOG_ERR("Failed to ensure address: 0x%04x", (uint16_t)s_addr_rc);
  }

  pbl_sem_give(&s_host_started);
#ifdef CONFIG_BT_ADV
  pbl_bt__adv_handle_sync();
#endif
}

static void prv_reset_cb(int reason) {
  static uint32_t s_resets;

  /* A host that cannot resync resets hundreds of times a second: keep what led up to it. */
  s_resets++;
  if (s_resets <= 3U || (s_resets % 256U) == 0U) {
    PBL_LOG_WRN("NimBLE host reset %" PRIu32 " (reason: 0x%04x)", s_resets, (uint16_t)reason);
  }
#ifdef CONFIG_BT_CONTROLLER_DIAGNOSTICS
  pbl_bt_hci_uart_snapshot();
  if (s_resets == 1U) {
    char status[32];

    pbl_bt_hci_uart_copy_status(status, sizeof(status));
    PBL_LOG_WRN("First reset: %s, HCI %s", pbl_bt_hci_uart_reset_snapshot(), status);
  }
#endif
#ifdef CONFIG_BT_CONTROLLER_DA1468X
  /* The controller stopped answering HCI: restart it. */
  if (reason == BLE_HS_ETIMEOUT_HCI) {
    pbl_bt_hci_uart_controller_unresponsive();
  }
#endif
#ifdef CONFIG_BT_HOST_RESET_PANIC
  // The core dump has the controller's state, and the reboot recovers it.
  pbl_panic("NimBLE host reset 0x%04x", (uint16_t)reason);
#endif
}

static void prv_ble_hs_stop_cb(int status, void *arg) {
  pbl_sem_give(&s_host_stopped);
}

// ----------------------------------------------------------------------------------------
void pbl_bt_init(void) {
  pbl_bt__gattc_op_queue_init();

  nimble_port_init();
  pbl_bt__store_init();
  pbl_bt__responsiveness_init();
#ifdef CONFIG_SHELL
  pbl_bt__shell_init();
#endif

  ble_hs_cfg.sync_cb = prv_sync_cb;
  ble_hs_cfg.reset_cb = prv_reset_cb;

  nimble_port_pebble_init();
}

// Stops the host and waits for it, unless it is stopped already.
static void prv_stop_host(void) {
  bool stopped;
  int rc;

  s_state = STATE_STOPPING;
  (void)pbl_sem_take(&s_host_stopped, PBL_NO_WAIT);

  // No callback follows a refusal.
  rc = ble_hs_stop(&s_listener, prv_ble_hs_stop_cb, nullptr);
  if (rc == 0) {
    stopped = (pbl_sem_take(&s_host_stopped, PBL_MSEC(START_STOP_TIMEOUT_MS)) == 0);
    PBL_ASSERT(stopped, "NimBLE host stop timed out");
  } else if (rc != BLE_HS_EALREADY) {
    PBL_LOG_ERR("Failed to stop the NimBLE host: 0x%04x", (uint16_t)rc);
  }

  s_state = STATE_STOPPED;
  (void)ble_gatts_reset();
}

int pbl_bt_start(const uint8_t irk[16]) {
  int rc;

  if (s_state == STATE_STARTED) {
    return 0;
  }

  if (s_state != STATE_STOPPED) {
    return -EBUSY;
  }

#ifdef CONFIG_NIMBLE_HCI_UART_STM32
  // A controller that never came up would time the host start out below,
  // which crashes; report the failure instead.
  if (!pbl_bt_hci_uart_wait_ready(BT_HCI_UART_READY_TIMEOUT_MS)) {
    PBL_LOG_ERR("HCI controller not available");
    return -ENODEV;
  }
#endif

  s_state = STATE_STARTING;
  // One left by a host that synchronized again on its own.
  (void)pbl_sem_take(&s_host_started, PBL_NO_WAIT);

  pbl_bt__store_set_local_irk(irk);

#ifdef CONFIG_BT_CONTROLLER_CC2564
  // GATT first, as the stock firmware and recovery have it: Service Changed
  // then sits at the stock handle (0x0003), which phones that cached the stock
  // layout honor, so they rediscover ours.
  ble_svc_gatt_init();
  ble_svc_gap_init();
#else
  ble_svc_gap_init();
  ble_svc_gatt_init();
#endif
  rc = pbl_bt_gatts_add_services();
  if (rc != 0) {
    (void)ble_gatts_reset();
    s_state = STATE_STOPPED;
    return -EIO;
  }

  ble_hs_sched_start();
#if defined(CONFIG_BT_CONTROLLER_DA1468X) || defined(CONFIG_BT_CONTROLLER_CC2564)
  // A host that cannot sync with the controller leaves Bluetooth off instead
  // of crashing, since a crash loop would end in the bootloader starting PRF.
  // Feed the caller's task watchdog meanwhile.
  bool started = false;

  for (uint32_t waited_ms = 0U; !started && waited_ms < START_STOP_TIMEOUT_MS; waited_ms += 1000U) {
    pbl_task_wdt_feed_self();
    started = (pbl_sem_take(&s_host_started, PBL_MSEC(1000U)) == 0);
  }
  pbl_task_wdt_feed_self();
  if (!started) {
    PBL_LOG_ERR("NimBLE host start timed out");
    prv_stop_host();
    return -ETIMEDOUT;
  }
#else
  if (pbl_sem_take(&s_host_started, PBL_MSEC(START_STOP_TIMEOUT_MS)) != 0) {
    // core_dump wakes the LCPU itself, so its RAM is captured here too.
    pbl_panic("NimBLE host start timed out");
  }
#endif

  if (s_addr_rc != 0) {
    prv_stop_host();
    return -EADDRNOTAVAIL;
  }

  s_state = STATE_STARTED;

  return 0;
}

void pbl_bt_stop(void) {
  if (s_state != STATE_STARTED) {
    return;
  }

  prv_stop_host();
}
