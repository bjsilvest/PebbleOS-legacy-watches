/* SPDX-FileCopyrightText: 2025 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "nimble_store.h"
#include "services/services.h"

#include <pbl/bluetooth/hci_uart.h>
#include <pbl/bluetooth/id_addr.h>
#include <pbl/bluetooth/init.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/types.h>
#include <pbl/logging/logging.h>
#include <pbl/task_wdt/task_wdt.h>

#include <comm/bt_lock.h>
#include <host/ble_hs.h>
#include <host/ble_hs_stop.h>
#include <host/util/util.h>
#include <kernel/pebble_tasks.h>
#include <nimble/nimble_port.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

PBL_LOG_MODULE_DEFINE(bt, CONFIG_BT_LOG_LEVEL);

static const uint32_t s_bt_stack_start_stop_timeout_ms = 10000;

#ifdef CONFIG_BT_HCI_UART_STM32
// Long enough for the transport to retry booting its controller; the wait
// feeds the caller's task watchdog.
#ifdef CONFIG_BT_CONTROLLER_CC2564
// The CC2564 is held off for seconds before each of its start attempts.
#define BT_HCI_UART_READY_TIMEOUT_MS 30000U
#else
#define BT_HCI_UART_READY_TIMEOUT_MS 8000U
#endif
#endif

extern void nimble_discover_init(void);
extern void nimble_gattc_op_queue_init(void);

#if NIMBLE_CFG_CONTROLLER
static struct pbl_thread s_ll_thread;
PBL_THREAD_STACK_DEFINE(s_ll_task_stack, CONFIG_BT_LL_THREAD_STACK_SIZE);
#endif
static struct pbl_thread s_host_thread;
PBL_THREAD_STACK_DEFINE(s_host_task_stack, CONFIG_BT_HOST_THREAD_STACK_SIZE);
static PBL_SEM_DEFINE(s_host_started, 0, 1);
static PBL_SEM_DEFINE(s_host_stopped, 0, 1);
static struct ble_hs_stop_listener s_listener;

typedef enum {
  DriverStateStopped,
  DriverStateStarting,
  DriverStateStarted,
  DriverStateStopping,
} DriverState;

// Host start/stop run to completion or crash on timeout, so this stays in sync
// with the vendor's ble_hs_enabled_state (Stopped<->OFF, Started<->ON).
static DriverState s_driver_state = DriverStateStopped;

static int prv_ensure_addr(void);
#define LL_MAX_TX_OCTETS  251
#define LL_MAX_TX_TIME_US 2120

static void prv_sync_cb(void) {
  PBL_LOG_DBG("NimBLE host synchronized");

  // Controllers default to 27-byte LL PDUs when transmitting.
  int rc = ble_gap_write_sugg_def_data_len(LL_MAX_TX_OCTETS, LL_MAX_TX_TIME_US);
  if (rc != 0) {
    PBL_LOG_WRN("Failed to set the default data length (0x%04x)", (uint16_t)rc);
  }

  pbl_sem_give(&s_host_started);
  // A host reset clears our identity address; pbl_bt_start() sets it on the first sync.
  if (s_driver_state == DriverStateStarted) {
    int rc = prv_ensure_addr();
    if (rc != 0) {
      PBL_LOG_ERR("Failed to restore address after host reset: 0x%04x", (uint16_t)rc);
    }
  }
  pbl_bt_handle_host_resynced();
}

static void prv_reset_cb(int reason) {
  // A host that cannot resync resets hundreds of times a second: log the
  // first few and then a count, so the flash log keeps what led up to it.
  static uint32_t s_resets;
  s_resets++;
  if (s_resets <= 3U || (s_resets % 256U) == 0U) {
    PBL_LOG_WRN("NimBLE host reset %lu (reason: 0x%04x)", (unsigned long)s_resets,
                (uint16_t)reason);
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
  // The controller stopped answering HCI: restart it.
  if (reason == BLE_HS_ETIMEOUT_HCI) {
    pbl_bt_hci_uart_controller_unresponsive();
  }
#endif
#ifdef CONFIG_BT_HCI_SF32LB52
  // Controller stopped answering HCI. Crash so the coredump captures LCPU RAM
  // (core_dump wakes the LCPU itself); the reboot cold-recovers the controller.
  pbl_panic("NimBLE host reset 0x%04x; captured LCPU RAM", (uint16_t)reason);
#endif
}

static int prv_ensure_addr(void) {
#ifdef CONFIG_BT_ID_ADDR
  struct pbl_bt_addr addr;
  enum pbl_bt_id_addr_type type;
  int rc;

#ifdef CONFIG_BT_ID_ADDR_PREFER_PUBLIC
  // NimBLE advertises from a random address whenever one is set, so set none
  // when the controller has a public address.
  if (ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, nullptr, nullptr) == 0) {
    return 0;
  }
#endif

  rc = pbl_bt_id_addr_get(&addr, &type);
  if (rc != 0) {
    PBL_LOG_ERR("No identity address (%d)", rc);
    return BLE_HS_ENOADDR;
  }

  // A public one is programmed into the controller by its transport.
  if (type == PBL_BT_ID_ADDR_RANDOM_STATIC) {
    rc = ble_hs_id_set_rnd(addr.octets);
    if (rc != 0) {
      return rc;
    }
  }
#endif

  return ble_hs_util_ensure_addr(0);
}

static void prv_host_task_main(void *unused) {
  PBL_LOG_DBG("NimBLE host task started");

  ble_hs_cfg.sync_cb = prv_sync_cb;
  ble_hs_cfg.reset_cb = prv_reset_cb;

  PBL_ASSERTN(pbl_task_wdt_add(nullptr, CONFIG_TASK_WDT_TIMEOUT_MS, nullptr, nullptr) >= 0);

  struct ble_npl_eventq *evq = nimble_port_get_dflt_eventq();
  while (1) {
    pbl_task_wdt_set_waiting(true);
    struct ble_npl_event *ev = ble_npl_eventq_get(evq, BLE_NPL_TIME_FOREVER);
    pbl_task_wdt_set_waiting(false);
    ble_npl_event_run(ev);
  }
}

static void prv_ble_hs_stop_cb(int status, void *arg) {
  pbl_sem_give(&s_host_stopped);
}

// ----------------------------------------------------------------------------------------
void pbl_bt_init(void) {
  bt_lock_init();

  nimble_discover_init();
  nimble_gattc_op_queue_init();

  nimble_port_init();
  nimble_store_init();

  struct pbl_thread_attr host_attr = {
    .name = "NimbleHost",
    .entry = prv_host_task_main,
    .prio = CONFIG_BT_HOST_THREAD_PRIO,
    .privileged = true,
    .stack = s_host_task_stack,
    .stack_size = sizeof(s_host_task_stack),
  };

  PBL_ASSERTN(pbl_thread_create(&s_host_thread, &host_attr) == 0);
  pebble_task_register(PebbleTask_BTHost, &s_host_thread);

#if NIMBLE_CFG_CONTROLLER
  struct pbl_thread_attr ll_attr = {
    .name = "NimbleLL",
    .entry = nimble_port_ll_task_func,
    .prio = CONFIG_BT_LL_THREAD_PRIO,
    .privileged = true,
    .stack = s_ll_task_stack,
    .stack_size = sizeof(s_ll_task_stack),
  };

  PBL_ASSERTN(pbl_thread_create(&s_ll_thread, &ll_attr) == 0);
  pebble_task_register(PebbleTask_BTController, &s_ll_thread);
#endif
}

bool pbl_bt_start(struct pbl_bt_config *config) {
  int rc;
  bool f_rc;

  if (s_driver_state == DriverStateStarted) {
    PBL_LOG_WRN("Driver already started; skipping start");
    return true;
  }

  if (s_driver_state != DriverStateStopped) {
    PBL_LOG_ERR("Unexpected driver state %u; refusing to start", (unsigned)s_driver_state);
    return false;
  }

#ifdef CONFIG_BT_HCI_UART_STM32
  // A controller that never came up would time the host start out below,
  // which crashes; report the failure instead.
  if (!pbl_bt_hci_uart_wait_ready(BT_HCI_UART_READY_TIMEOUT_MS)) {
    PBL_LOG_ERR("HCI controller not available");
    return false;
  }
#endif

  s_driver_state = DriverStateStarting;
  // Drain a stale host_started signal (e.g. from an autonomous host re-sync)
  // so we wait for *this* start to sync.
  (void)(pbl_sem_take(&s_host_started, PBL_NO_WAIT) == 0);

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
  rc = pbl_bt__services_init(&config->dis_info);
  if (rc != 0) {
    (void)ble_gatts_reset();
    s_driver_state = DriverStateStopped;
    return false;
  }

  ble_hs_sched_start();
#if defined(CONFIG_BT_CONTROLLER_DA1468X) || defined(CONFIG_BT_CONTROLLER_CC2564)
  // The controller is built out of tree or still unproven: a host that cannot
  // sync with it leaves Bluetooth off instead of crashing, since a crash loop
  // would end in the bootloader starting PRF. Feed the caller's task watchdog
  // meanwhile.
  f_rc = false;
  for (uint32_t waited_ms = 0U; !f_rc && waited_ms < s_bt_stack_start_stop_timeout_ms;
       waited_ms += 1000U) {
    pbl_task_wdt_feed_self();
    f_rc = (pbl_sem_take(&s_host_started, PBL_MSEC(1000U)) == 0);
  }
  pbl_task_wdt_feed_self();
  if (!f_rc) {
    PBL_LOG_ERR("NimBLE host start timed out");
    goto err;
  }
#else
  f_rc = (pbl_sem_take(&s_host_started, PBL_MSEC(s_bt_stack_start_stop_timeout_ms)) == 0);
  if (!f_rc) {
    // core_dump wakes the LCPU itself, so its RAM is captured here too.
    pbl_panic("NimBLE host start timed out");
  }
#endif

  rc = prv_ensure_addr();
  if (rc != 0) {
    PBL_LOG_ERR("Failed to ensure address: 0x%04x", (uint16_t)rc);
    goto err;
  }

  s_driver_state = DriverStateStarted;
  return true;

err:
  s_driver_state = DriverStateStopping;
  (void)(pbl_sem_take(&s_host_stopped, PBL_NO_WAIT) == 0);
  rc = ble_hs_stop(&s_listener, prv_ble_hs_stop_cb, nullptr);
  if (rc == BLE_HS_EALREADY) {
    s_driver_state = DriverStateStopped;
    return false;
  } else if (rc != 0) {
    PBL_LOG_ERR("Failed to stop NimBLE host after start failure: 0x%04x", (uint16_t)rc);
    return false;
  }

  f_rc = (pbl_sem_take(&s_host_stopped, PBL_MSEC(s_bt_stack_start_stop_timeout_ms)) == 0);
  PBL_ASSERT(f_rc, "NimBLE host stop timed out after start failure");

  s_driver_state = DriverStateStopped;
  (void)ble_gatts_reset();

  return false;
}

void pbl_bt_stop(void) {
  bool f_rc;

  s_driver_state = DriverStateStopping;
  (void)(pbl_sem_take(&s_host_stopped, PBL_NO_WAIT) == 0);
  ble_hs_stop(&s_listener, prv_ble_hs_stop_cb, nullptr);
  f_rc = (pbl_sem_take(&s_host_stopped, PBL_MSEC(s_bt_stack_start_stop_timeout_ms)) == 0);
  PBL_ASSERT(f_rc, "NimBLE host stop timed out");
  s_driver_state = DriverStateStopped;

  ble_gatts_reset();

  nimble_store_unload();
}

void pbl_bt_power_down_controller_on_boot(void) {
}
