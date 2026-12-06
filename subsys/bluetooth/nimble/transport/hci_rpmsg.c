/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * HCI transport for the NimBLE host over the generic RPMsg
 * subsystem (subsys/ipc): one link towards the network
 * core's hci_ipc controller firmware, one endpoint carrying H4-
 * framed HCI packets ("nrf_bt_hci", the zephyr,bt-hci-ipc binding
 * default hardcoded in the sample).  The RPMsg link layer owns the
 * shared-memory bring-up and the peer's start; this file only
 * frames and dispatches HCI packets between that endpoint and the
 * NimBLE transport API.
 */

#include <stdint.h>
#include <string.h>

#include <eas/config.h>

#include <generated/dt_devices.h>

#include <nimble/ble.h>
#include <nimble/hci_common.h>
#include <nimble/transport.h>
#include <os/os.h>

#include <eas/ipc/ipc.h>

#include "hci_rpmsg.h"
#include <eas/log.h>

EAS_LOG_REGISTER(bt_hci, CONFIG_BLUETOOTH_LOG_LEVEL);

/* H4 packet type byte (the wire format the hci_ipc firmware uses). */
#define HCI_H4_CMD 0x01
#define HCI_H4_ACL 0x02
#define HCI_H4_EVT 0x04
#define HCI_H4_ISO 0x05

/* Doorbell channels of the hci_ipc pairing: channel 0 carries
 * app->net kicks, channel 1 net->app (each core wires its own
 * SEND/RECEIVE registers; see the IPC driver header). */
#define BT_RPMSG_TX_CHANNEL 0u
#define BT_RPMSG_RX_CHANNEL 1u

/* RPMsg buffer size the hci_ipc firmware builds its pools from:
 * open-amp's RPMSG_BUFFER_SIZE default.  Both sides must agree on
 * it (the shared-memory layout formulas depend on it), so it is a
 * property of this wire pairing, not of the generic link. */
#define BT_RPMSG_BUF_SIZE 512u

static struct rpmsg_link link;
static struct rpmsg_ept hci_ept;
static char rx_stack[CONFIG_BT_RX_STACK_SIZE];

/* ---- RX: endpoint message -> NimBLE host ---------------------------- */

static int evt_is_discardable(const uint8_t *evt, uint16_t len)
{
	/* [0] event code, [1] param len, [2] LE subevent. */
	if (len < 3 || evt[0] != BLE_HCI_EVCODE_LE_META || evt[1] < 1)
		return 0;
	return evt[2] == BLE_HCI_LE_SUBEV_ADV_RPT;
}

static void handle_hci_pkt(const uint8_t *data, uint16_t len)
{
	uint16_t plen = len - 1u;
	int rc;

	switch (data[0]) {
		case HCI_H4_EVT: {
			void *buf = ble_transport_alloc_evt(evt_is_discardable(data + 1, plen));

			if (buf == NULL)
				return;
			memcpy(buf, data + 1, plen);
			rc = ble_transport_to_hs_evt(buf);
			if (rc != 0)
				ble_transport_free(buf);
			break;
		}
		case HCI_H4_ACL: {
			struct os_mbuf *om = ble_transport_alloc_acl_from_ll();

			if (om == NULL)
				return;
			rc = os_mbuf_append(om, data + 1, plen);
			if (rc == 0) {
				rc = ble_transport_to_hs_acl(om);
				if (rc != 0)
					os_mbuf_free_chain(om);
			} else {
				os_mbuf_free_chain(om);
			}
			break;
		}
		case HCI_H4_ISO: {
			struct os_mbuf *om = ble_transport_alloc_iso_from_ll();

			if (om == NULL)
				return;
			rc = os_mbuf_append(om, data + 1, plen);
			if (rc == 0) {
				rc = ble_transport_to_hs_iso(om);
				if (rc != 0)
					os_mbuf_free_chain(om);
			} else {
				os_mbuf_free_chain(om);
			}
			break;
		}
		default:
			break;
	}
}

static void hci_recv(struct rpmsg_ept *ept, const void *data, uint16_t len)
{
	(void)ept;

	handle_hci_pkt(data, len);
}

/* ---- TX: NimBLE host -> endpoint message ---------------------------- */

int ble_transport_to_ll_cmd_impl(void *buf)
{
	uint8_t *cmd = buf;
	uint16_t len = (uint16_t)(3u + cmd[2]);
	uint8_t frame[1u + 3u + 255u];
	int rc;

	frame[0] = HCI_H4_CMD;
	memcpy(frame + 1, cmd, len);

	rc = rpmsg_ept_send(&hci_ept, frame, (uint16_t)(len + 1u));
	ble_transport_free(buf);

	return rc == 0 ? 0 : BLE_ERR_MEM_CAPACITY;
}

int ble_transport_to_ll_acl_impl(struct os_mbuf *om)
{
	uint16_t len = 4u + get_le16(&om->om_data[2]);
	uint8_t frame[1u + 4u + 251u];
	int rc;

	/* The rpmsg payload must be contiguous while HCI ACL
	 * packets can span mbufs. */
	if (len > 4u + 251u)
		len = 4u + 251u;
	os_mbuf_copydata(om, 0, len, frame + 1);

	frame[0] = HCI_H4_ACL;
	rc = rpmsg_ept_send(&hci_ept, frame, (uint16_t)(len + 1u));
	os_mbuf_free_chain(om);

	return rc == 0 ? 0 : BLE_ERR_MEM_CAPACITY;
}

int ble_transport_to_ll_iso_impl(struct os_mbuf *om)
{
	uint16_t len = 4u + BLE_HCI_ISO_LENGTH(get_le16(&om->om_data[2]));
	uint8_t frame[1u + 4u + 251u];
	int rc;

	if (len > 4u + 251u)
		len = 4u + 251u;
	os_mbuf_copydata(om, 0, len, frame + 1);

	frame[0] = HCI_H4_ISO;
	rc = rpmsg_ept_send(&hci_ept, frame, (uint16_t)(len + 1u));
	os_mbuf_free_chain(om);

	return rc == 0 ? 0 : BLE_ERR_MEM_CAPACITY;
}

/* ---- bring-up ------------------------------------------------------- */

void ble_transport_ll_init(void)
{
	struct rpmsg_link_cfg cfg = {
		.ipc = DT_ALIAS_IPC0,
		.tx_channel = BT_RPMSG_TX_CHANNEL,
		.rx_channel = BT_RPMSG_RX_CHANNEL,
		.shm_base = CONFIG_BT_HCI_IPC_SHM_BASE,
		.shm_size = CONFIG_BT_HCI_IPC_SHM_SIZE,
		.buf_size = BT_RPMSG_BUF_SIZE,
		.rx_stack = rx_stack,
		.rx_stack_size = sizeof(rx_stack),
		.rx_priority = CONFIG_BT_RX_PRIORITY,
	};

	if (rpmsg_link_init(&link, &cfg) != 0) {
		EAS_LOG_ERR(bt_hci, "rpmsg link init failed (shared-memory geometry?)");
		return;
	}

	rpmsg_ept_open(&hci_ept, &link, BT_RCI_EPT_NAME, hci_recv, NULL);

	EAS_LOG_INF(bt_hci, "network core released");
}
