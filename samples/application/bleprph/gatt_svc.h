/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * GATT server of the bleprph demo: the Nordic UART Service plus a
 * "eastra demo" service that exercises every GATT operation kind.
 */
#ifndef EAS_SAMPLE_BT_BLEPRPH_GATT_SVC_H
#define EAS_SAMPLE_BT_BLEPRPH_GATT_SVC_H

#include <stdbool.h>
#include <stdint.h>

#include <host/ble_gap.h>
#include <host/ble_gatt.h>
#include <host/ble_uuid.h>

/* Application error codes live in 0x80..0x9F (the "Application Error" range). */
#define BLEPRPH_ATT_ERR_RANGE 0x80
#define NUS_TX_MAX            256 /* longest NUS payload echoed / sent in one go */
#define BLEPRPH_VALUE_MAX     1000

/* What the connected client has subscribed to (one CCCD write each). */
struct bleprph_gatt_peer {
	bool nus_tx_notify;
	bool value_notify;
	bool heartbeat_notify;
	bool indicate_indicate;
};

struct bleprph_gatt_stats {
	uint32_t nus_rx_bytes;
	uint32_t nus_rx_writes;
	uint32_t value;
	uint32_t heartbeat;
	uint32_t indications;
	uint32_t sink_bytes;
};

/* Register the services (after eas_bt_init(), before eas_bt_run()). */
int bleprph_gatt_init(void);
const ble_uuid128_t *bleprph_gatt_nus_uuid(void);

/* Per-connection state, driven by the GAP event handler in bleprph.c. */
void bleprph_gatt_on_connect(uint16_t conn_handle);
void bleprph_gatt_on_disconnect(uint16_t conn_handle);
void bleprph_gatt_on_subscribe(const struct ble_gap_event *event);
void bleprph_gatt_on_notify_tx(const struct ble_gap_event *event);

/* Server-originated updates. */
int bleprph_nus_send(const void *data, uint16_t len);
void bleprph_demo_heartbeat(void);
int bleprph_demo_set(uint32_t value);
int bleprph_demo_indicate(void);

bool bleprph_gatt_connected(void);
uint16_t bleprph_gatt_conn_handle(void); /* BLE_HS_CONN_HANDLE_NONE when idle */
const struct bleprph_gatt_peer *bleprph_gatt_peer(void);
const struct bleprph_gatt_stats *bleprph_gatt_stats(void);

#endif /* EAS_SAMPLE_BT_BLEPRPH_GATT_SVC_H */
