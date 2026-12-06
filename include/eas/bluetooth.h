/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Bluetooth subsystem public API
 *
 * Brings the NimBLE host (third_party/mynewt-nimble, via the west
 * workspace) on top of the eastra kernel and the HCI transport
 * towards the controller.  Application-facing Bluetooth APIs (GAP,
 * GATT, ...) come straight from the NimBLE headers; this header
 * only covers subsystem lifecycle.
 *
 * Typical bring-up from an application thread (the two-step shape
 * gives the application a window to register NimBLE services
 * between host initialization and the host thread starting):
 *
 *   ble_hs_cfg.sync_cb = on_sync;      // configure NimBLE first
 *   eas_bt_init();                     // host + transport init
 *   ble_svc_gap_init();                // ... plus own services
 *   eas_bt_run();                      // start the host thread
 */

#ifndef EAS_SUBSYS_BLUETOOTH_H
#define EAS_SUBSYS_BLUETOOTH_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the Bluetooth subsystem.
 *
 * Releases the network core from reset, initializes the NimBLE host
 * (the caller's @c ble_hs_cfg callbacks must already be in place:
 * @c nimble_port_init -> @c ble_hs_init reads them) and brings up
 * the HCI transport (RPMsg over IPC).  Nothing is scheduled yet.
 *
 * @return 0 on success, negative errno on failure.
 */
int eas_bt_init(void);

/**
 * @brief Start the Bluetooth host thread.
 *
 * Spawns the thread running the NimBLE default event queue
 * (@c nimble_port_run); host/controller synchronization starts
 * from here, landing in @c ble_hs_cfg.sync_cb.
 *
 * @return 0 on success, negative errno on failure.
 */
int eas_bt_run(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SUBSYS_BLUETOOTH_H */
