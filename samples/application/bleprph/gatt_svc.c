/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * GATT server of the bleprph demo.  Two primary services on top of GAP:
 *
 *   Nordic UART Service (NUS)  6E400001-B5A3-F393-E0A9-E50E24DCCA9E
 *     RX 6E400002  write / write-without-response  -- everything written here
 *                 is echoed back on TX
 *     TX 6E400003  notify (+CCCD)                  -- also fed by 'bt nus <text>'
 *
 *   eastra demo service         EA5A0001-B5A3-F393-E0A9-E50E24DCCA9E
 *     EA5A0002  read only         -- a UTF-8 string
 *     EA5A0003  read/write/notify -- uint32 in 0..BLEPRPH_VALUE_MAX; anything
 *                 else is refused with BLEPRPH_ATT_ERR_RANGE; changed values are
 *                 notified to subscribers ('bt demo set' or a client write)
 *     EA5A0004  notify             -- uint32 heartbeat counter, one per period
 *     EA5A0005  indicate           -- uint32, the client has to acknowledge it
 *     EA5A0006  write-no-rsp only  -- byte sink: a read is "Read Not Permitted"
 *
 * Values are little-endian on the attribute, as everything on air.
 */

#include <string.h>

#include <eas/config.h>
#include <eas/log.h>

#include <host/ble_gatt.h>
#include <host/ble_hs.h>
#include <host/ble_uuid.h>
#include <nimble/ble.h>

#include "gatt_svc.h"

EAS_LOG_REGISTER(bleprph_svc, CONFIG_SAMPLE_BT_BLEPRPH_LOG_LEVEL);

/* A 128-bit UUID is stored least-significant byte first (the on-air order). */
#define NUS_UUID128(n)                                                                           \
	BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, \
			 (n) & 0xff, ((n) >> 8) & 0xff, 0x40, 0x6e)
#define DEMO_UUID128(n)                                                                          \
	BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, \
			 (n) & 0xff, ((n) >> 8) & 0xff, 0x5a, 0xea)

static const ble_uuid128_t nus_svc_uuid = NUS_UUID128(0x0001);
static const ble_uuid128_t nus_rx_uuid = NUS_UUID128(0x0002);
static const ble_uuid128_t nus_tx_uuid = NUS_UUID128(0x0003);
static const ble_uuid128_t demo_svc_uuid = DEMO_UUID128(0x0001);
static const ble_uuid128_t demo_ro_uuid = DEMO_UUID128(0x0002);
static const ble_uuid128_t demo_value_uuid = DEMO_UUID128(0x0003);
static const ble_uuid128_t demo_hb_uuid = DEMO_UUID128(0x0004);
static const ble_uuid128_t demo_ind_uuid = DEMO_UUID128(0x0005);
static const ble_uuid128_t demo_sink_uuid = DEMO_UUID128(0x0006);

static const char demo_ro_value[] = "Hello from eastra on nRF5340!";

/* Attribute handles handed out at registration; notifications need them. */
static uint16_t g_nus_tx_handle;
static uint16_t g_value_handle;
static uint16_t g_hb_handle;
static uint16_t g_ind_handle;

static uint16_t g_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static struct bleprph_gatt_peer g_peer;
static struct bleprph_gatt_stats g_stats;

static int access_not_permitted(uint16_t conn_handle, uint16_t attr_handle,
				struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	(void)conn_handle;
	(void)attr_handle;
	(void)ctxt;
	(void)arg;
	return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

/* ---- attribute helpers ---------------------------------------------- */

static int read_flat(struct ble_gatt_access_ctxt *ctxt, const void *data, uint16_t len)
{
	return os_mbuf_append(ctxt->om, data, len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int write_flat(struct ble_gatt_access_ctxt *ctxt, void *dst, uint16_t len)
{
	if (OS_MBUF_PKTLEN(ctxt->om) != len)
		return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
	if (ble_hs_mbuf_to_flat(ctxt->om, dst, len, NULL) != 0)
		return BLE_ATT_ERR_UNLIKELY;
	return 0;
}

/* Notify/indicate an arbitrary value on a handle; the mbuf is consumed. */
static int indicate_custom(uint16_t attr_handle, const void *data, uint16_t len, bool indicate)
{
	struct os_mbuf *om;
	int rc;

	if (g_conn_handle == BLE_HS_CONN_HANDLE_NONE)
		return BLE_HS_ENOTCONN;
	om = ble_hs_mbuf_from_flat(data, len);
	if (om == NULL)
		return BLE_HS_ENOMEM;
	rc = indicate ? ble_gatts_indicate_custom(g_conn_handle, attr_handle, om)
		      : ble_gatts_notify_custom(g_conn_handle, attr_handle, om);
	return rc;
}

/* ---- NUS -------------------------------------------------------------- */

static int nus_rx_access(uint16_t conn_handle, uint16_t attr_handle,
			 struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	(void)conn_handle;
	(void)attr_handle;
	(void)arg;
	static uint8_t echo[NUS_TX_MAX];
	uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
	int rc;

	if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
		return BLE_ATT_ERR_UNLIKELY;
	if (len > NUS_TX_MAX)
		return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
	if (ble_hs_mbuf_to_flat(ctxt->om, echo, len, NULL) != 0)
		return BLE_ATT_ERR_UNLIKELY;

	g_stats.nus_rx_bytes += len;
	g_stats.nus_rx_writes++;

	if (!g_peer.nus_tx_notify) {
		EAS_LOG_INF(bleprph_svc, "nus rx %u bytes (client not subscribed to TX)", len);
		return 0;
	}
	/* Loopback: what arrived on RX leaves on TX. */
	rc = bleprph_nus_send(echo, len);
	if (rc != 0)
		EAS_LOG_WRN(bleprph_svc, "nus echo failed: %d", rc);
	return 0;
}

int bleprph_nus_send(const void *data, uint16_t len)
{
	if (!g_peer.nus_tx_notify)
		return BLE_HS_EALREADY;
	return indicate_custom(g_nus_tx_handle, data, len, false);
}

/* ---- eastra demo service --------------------------------------------- */

static int demo_ro_access(uint16_t conn_handle, uint16_t attr_handle,
			  struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	(void)conn_handle;
	(void)attr_handle;
	(void)arg;
	if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR)
		return BLE_ATT_ERR_UNLIKELY;
	return read_flat(ctxt, demo_ro_value, sizeof(demo_ro_value) - 1);
}

static int demo_value_access(uint16_t conn_handle, uint16_t attr_handle,
			     struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	(void)conn_handle;
	(void)attr_handle;
	(void)arg;
	uint32_t value;
	int rc;

	switch (ctxt->op) {
		case BLE_GATT_ACCESS_OP_READ_CHR:
			return read_flat(ctxt, &g_stats.value, sizeof(g_stats.value));
		case BLE_GATT_ACCESS_OP_WRITE_CHR:
			rc = write_flat(ctxt, &value, sizeof(value));
			if (rc != 0)
				return rc;
			if (value > BLEPRPH_VALUE_MAX)
				return BLEPRPH_ATT_ERR_RANGE;
			g_stats.value = value;
			EAS_LOG_INF(bleprph_svc, "value <- %lu", (unsigned long)value);
			if (g_peer.value_notify)
				indicate_custom(g_value_handle, &g_stats.value,
						sizeof(g_stats.value), false);
			return 0;
		default:
			return BLE_ATT_ERR_UNLIKELY;
	}
}

static int demo_sink_access(uint16_t conn_handle, uint16_t attr_handle,
			    struct ble_gatt_access_ctxt *ctxt, void *arg)
{
	(void)conn_handle;
	(void)attr_handle;
	(void)arg;
	uint16_t len;

	if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
		return BLE_ATT_ERR_UNLIKELY;
	len = OS_MBUF_PKTLEN(ctxt->om);
	g_stats.sink_bytes += len;
	EAS_LOG_INF(bleprph_svc, "sink: %u bytes", len);
	return 0;
}

static const struct ble_gatt_svc_def gatt_svcs[] = {
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = &nus_svc_uuid.u,
		.characteristics =
			(struct ble_gatt_chr_def[]){
				{
					.uuid = &nus_rx_uuid.u,
					.access_cb = nus_rx_access,
					.flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
				},
				{
					.uuid = &nus_tx_uuid.u,
					.access_cb = access_not_permitted,
					.flags = BLE_GATT_CHR_F_NOTIFY,
				},
				{
					0, /* no more characteristics in this service */
				}},
	},
	{
		.type = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid = &demo_svc_uuid.u,
		.characteristics =
			(struct ble_gatt_chr_def[]){
				{
					.uuid = &demo_ro_uuid.u,
					.access_cb = demo_ro_access,
					.flags = BLE_GATT_CHR_F_READ,
				},
				{
					.uuid = &demo_value_uuid.u,
					.access_cb = demo_value_access,
					.flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
						 BLE_GATT_CHR_F_WRITE_NO_RSP |
						 BLE_GATT_CHR_F_NOTIFY,
				},
				{
					.uuid = &demo_hb_uuid.u,
					.access_cb = access_not_permitted,
					.flags = BLE_GATT_CHR_F_NOTIFY,
				},
				{
					.uuid = &demo_ind_uuid.u,
					.access_cb = access_not_permitted,
					.flags = BLE_GATT_CHR_F_INDICATE,
				},
				{
					.uuid = &demo_sink_uuid.u,
					.access_cb = demo_sink_access,
					.flags = BLE_GATT_CHR_F_WRITE_NO_RSP,
				},
				{
					0, /* no more characteristics in this service */
				}},
	},
	{
		0, /* no more services */
	},
};

/* The host walks the table once at startup and tells us the handles. */
static void gatt_register_cb(struct ble_gatt_register_ctxt *ctxt, void *arg)
{
	(void)arg;
	char buf[BLE_UUID_STR_LEN];

	switch (ctxt->op) {
		case BLE_GATT_REGISTER_OP_SVC:
			EAS_LOG_INF(bleprph_svc, "svc %s start_handle=%u",
				    ble_uuid_to_str(ctxt->svc.svc_def->uuid, buf),
				    ctxt->svc.handle);
			break;
		case BLE_GATT_REGISTER_OP_CHR:
			if (ctxt->chr.chr_def->uuid == &nus_tx_uuid.u) {
				g_nus_tx_handle = ctxt->chr.val_handle;
			} else if (ctxt->chr.chr_def->uuid == &demo_value_uuid.u) {
				g_value_handle = ctxt->chr.val_handle;
			} else if (ctxt->chr.chr_def->uuid == &demo_hb_uuid.u) {
				g_hb_handle = ctxt->chr.val_handle;
			} else if (ctxt->chr.chr_def->uuid == &demo_ind_uuid.u) {
				g_ind_handle = ctxt->chr.val_handle;
			}
			break;
		default:
			break;
	}
}

int bleprph_gatt_init(void)
{
	int rc;

	ble_hs_cfg.gatts_register_cb = gatt_register_cb;

	rc = ble_gatts_count_cfg(gatt_svcs);
	if (rc != 0) {
		EAS_LOG_ERR(bleprph_svc, "gatt count failed: %d", rc);
		return rc;
	}
	rc = ble_gatts_add_svcs(gatt_svcs);
	if (rc != 0) {
		EAS_LOG_ERR(bleprph_svc, "gatt add failed: %d", rc);
		return rc;
	}
	return 0;
}

const ble_uuid128_t *bleprph_gatt_nus_uuid(void)
{
	return &nus_svc_uuid;
}

/* ---- connection state ------------------------------------------------- */

void bleprph_gatt_on_connect(uint16_t conn_handle)
{
	g_conn_handle = conn_handle;
	memset(&g_peer, 0, sizeof(g_peer));
}

void bleprph_gatt_on_disconnect(uint16_t conn_handle)
{
	if (conn_handle == g_conn_handle)
		g_conn_handle = BLE_HS_CONN_HANDLE_NONE;
	memset(&g_peer, 0, sizeof(g_peer));
}

/* A CCCD write: remember what the client wants to be told about. */
void bleprph_gatt_on_subscribe(const struct ble_gap_event *event)
{
	uint16_t handle = event->subscribe.attr_handle;

	if (handle == g_nus_tx_handle) {
		g_peer.nus_tx_notify = event->subscribe.cur_notify;
	} else if (handle == g_value_handle) {
		g_peer.value_notify = event->subscribe.cur_notify;
	} else if (handle == g_hb_handle) {
		g_peer.heartbeat_notify = event->subscribe.cur_notify;
	} else if (handle == g_ind_handle) {
		g_peer.indicate_indicate = event->subscribe.cur_indicate;
	}
	EAS_LOG_INF(bleprph_svc, "subscribe handle=%u notify=%u indicate=%u", handle,
		    event->subscribe.cur_notify, event->subscribe.cur_indicate);
}

/* Result of a notification / indication we sent. */
void bleprph_gatt_on_notify_tx(const struct ble_gap_event *event)
{
	if (event->notify_tx.status == BLE_HS_EDONE) {
		EAS_LOG_INF(bleprph_svc, "indication on handle %u acknowledged",
			    event->notify_tx.attr_handle);
	} else if (event->notify_tx.status != 0) {
		EAS_LOG_WRN(bleprph_svc, "%s on handle %u failed: %d",
			    event->notify_tx.indication ? "indication" : "notification",
			    event->notify_tx.attr_handle, event->notify_tx.status);
	}
}

/* ---- server-originated updates --------------------------------------- */

void bleprph_demo_heartbeat(void)
{
	g_stats.heartbeat++;
	if (!g_peer.heartbeat_notify)
		return;
	indicate_custom(g_hb_handle, &g_stats.heartbeat, sizeof(g_stats.heartbeat), false);
	if (g_stats.heartbeat % CONFIG_SAMPLE_BT_BLEPRPH_IND_EVERY == 0)
		bleprph_demo_indicate();
}

int bleprph_demo_set(uint32_t value)
{
	g_stats.value = value;
	if (!g_peer.value_notify)
		return 0;
	return indicate_custom(g_value_handle, &g_stats.value, sizeof(g_stats.value), false);
}

int bleprph_demo_indicate(void)
{
	int rc;

	if (!g_peer.indicate_indicate)
		return BLE_HS_EALREADY;
	g_stats.indications++;
	rc = indicate_custom(g_ind_handle, &g_stats.indications, sizeof(g_stats.indications), true);
	if (rc != 0)
		EAS_LOG_WRN(bleprph_svc, "indicate failed: %d", rc);
	return rc;
}

bool bleprph_gatt_connected(void)
{
	return g_conn_handle != BLE_HS_CONN_HANDLE_NONE;
}

uint16_t bleprph_gatt_conn_handle(void)
{
	return g_conn_handle;
}

const struct bleprph_gatt_peer *bleprph_gatt_peer(void)
{
	return &g_peer;
}

const struct bleprph_gatt_stats *bleprph_gatt_stats(void)
{
	return &g_stats;
}
