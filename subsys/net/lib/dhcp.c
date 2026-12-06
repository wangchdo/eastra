/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DHCP client (RFC 2131) over the BSD socket layer
 *
 * A socket-level consumer only, per the lib/ doctrine -- and it
 * stays one only because the stack's unconfigured state is DHCP
 * shaped: an interface with address AND netmask 0 routes EVERY
 * destination "on-subnet" ((dst & 0) == (ip & 0)), so the broadcast
 * DISCOVER flows out of a wildcard-bound UDP socket with source
 * 0.0.0.0, and ipv4_input() accepts every destination while the
 * interface is unaddressed, so the OFFER/ACK come back in.
 *
 * All packet fields are read and written BYTE-WISE: the BOOTP
 * payload lands 2 bytes past a 4-byte boundary (14+20+8 header),
 * so no u32 overlays on it.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/config.h>
#include <eas/net/dhcp.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/socket.h>

#define DHCP_CLI_PORT 68u
#define DHCP_SRV_PORT 67u
#define DHCP_MAGIC    0x63825363u

/* RFC 2131: clients should pad to the BOOTP minimum. */
#define DHCP_MSG_LEN 300u

/* BOOTP field offsets (byte-wise access, see the file header). */
enum {
	BOOTP_OP = 0,
	BOOTP_HTYPE = 1,
	BOOTP_HLEN = 2,
	BOOTP_HOPS = 3,
	BOOTP_XID = 4,
	BOOTP_SECS = 8,
	BOOTP_FLAGS = 10,
	BOOTP_CIADDR = 12,
	BOOTP_YIADDR = 16,
	BOOTP_CHADDR = 28,
	BOOTP_MAGIC = 236,
	BOOTP_OPTS = 240,
};

#define BOOTP_FLAG_BROADCAST 0x8000u

/* Option codes this client emits or consumes. */
#define OPT_SUBNET     1u
#define OPT_ROUTER     3u
#define OPT_DNS        6u
#define OPT_REQ_IP     50u
#define OPT_LEASE      51u
#define OPT_MSG_TYPE   53u
#define OPT_SRV_ID     54u
#define OPT_PARAM_LIST 55u
#define OPT_CLIENT_ID  61u
#define OPT_END        255u

#define MSG_DISCOVER 1u
#define MSG_OFFER    2u
#define MSG_REQUEST  3u
#define MSG_ACK      5u
#define MSG_NAK      6u

/* Single-threaded acquire: static frames keep them off small
 * thread stacks (the net_config caller runs on the main thread). */
static uint8_t dhcp_tx[DHCP_MSG_LEN];
static uint8_t dhcp_rx[DHCP_MSG_LEN];

/* The last DNS server learned from a lease (option 6); consumed by
 * the DNS client when no server is configured explicitly. */
static uint32_t dhcp_dns_learned;

/* The last successfully acquired lease, kept for late consumers
 * (applications asking "who served me?" after net_config ran). */
static bool dhcp_lease_valid;
static struct eas_dhcp_lease dhcp_last_lease;

uint32_t eas_dhcp_dns_server(void)
{
	return dhcp_dns_learned;
}

bool eas_dhcp_last_lease(struct eas_dhcp_lease *out)
{
	if (!dhcp_lease_valid)
		return false;
	if (out)
		*out = dhcp_last_lease;
	return true;
}

static void put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint32_t get_u32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Append one option (code, len, data) and return the next position. */
static uint8_t *opt_put(uint8_t *p, uint8_t code, uint8_t len, const uint8_t *data)
{
	p[0] = code;
	p[1] = len;
	memcpy(p + 2, data, len);
	return p + 2u + len;
}

/* Build the BOOTP message head (op .. chaddr, magic). */
static void bootp_head(uint8_t *msg, uint8_t op, uint32_t xid, const struct net_if *iface)
{
	memset(msg, 0, DHCP_MSG_LEN);
	msg[BOOTP_OP] = op;
	msg[BOOTP_HTYPE] = 1u; /* Ethernet */
	msg[BOOTP_HLEN] = iface->hwaddr_len;
	put_u32(msg + BOOTP_XID, xid);
	put_u32(msg + BOOTP_FLAGS, (uint32_t)(BOOTP_FLAG_BROADCAST << 16));
	memcpy(msg + BOOTP_CHADDR, iface->hwaddr, iface->hwaddr_len);
	put_u32(msg + BOOTP_MAGIC, DHCP_MAGIC);
}

static int dhcp_send(int s, const uint8_t *msg)
{
	struct sockaddr_in dst;

	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = net_htons(DHCP_SRV_PORT);
	dst.sin_addr.s_addr = 0xFFFFFFFFu; /* 255.255.255.255 */
	return sendto(s, msg, DHCP_MSG_LEN, (const struct sockaddr *)&dst, sizeof(dst));
}

/* Parse a BOOTREPLY: validates the header identity (op, htype/hlen,
 * our MAC, xid, magic cookie) and walks the options for the subset
 * this client consumes.  Returns the message type (53), or -1 when
 * the reply is not ours / malformed.  yiaddr lands in @p yiaddr. */
struct dhcp_reply {
	uint8_t msg_type;
	uint32_t yiaddr;
	uint32_t subnet;
	uint32_t router;
	uint32_t dns;
	uint32_t lease;
	uint32_t server_id;
};

static int dhcp_parse(const uint8_t *msg, size_t len, uint32_t xid, const struct net_if *iface,
		      struct dhcp_reply *out)
{
	if (len < BOOTP_OPTS || msg[BOOTP_OP] != 2u || msg[BOOTP_HTYPE] != 1u ||
	    msg[BOOTP_HLEN] != iface->hwaddr_len ||
	    memcmp(msg + BOOTP_CHADDR, iface->hwaddr, iface->hwaddr_len) != 0 ||
	    get_u32(msg + BOOTP_XID) != xid || get_u32(msg + BOOTP_MAGIC) != DHCP_MAGIC)
		return -1;

	memset(out, 0, sizeof(*out));
	/* Address fields come off the wire big-endian, which reads as
	 * the HOST-order value; the stack's convention stores the
	 * net_htonl() form (the net_if_set_* family and the
	 * NET_IP4_OCTET macros both assume it). */
	out->yiaddr = net_htonl(get_u32(msg + BOOTP_YIADDR));

	size_t i = BOOTP_OPTS;

	while (i + 1u < len) {
		uint8_t code = msg[i];

		if (code == OPT_END)
			break;
		if (code == 0u) { /* pad */
			i++;
			continue;
		}
		uint8_t olen = msg[i + 1u];

		if (i + 2u + olen > len)
			break;
		const uint8_t *val = msg + i + 2u;

		switch (code) {
			case OPT_MSG_TYPE:
				if (olen == 1u)
					out->msg_type = val[0];
				break;
			case OPT_SUBNET:
				if (olen == 4u)
					out->subnet = net_htonl(get_u32(val));
				break;
			case OPT_ROUTER:
				if (olen >= 4u)
					out->router = net_htonl(get_u32(val));
				break;
			case OPT_DNS:
				if (olen >= 4u)
					out->dns = net_htonl(get_u32(val));
				break;
			case OPT_LEASE:
				if (olen == 4u)
					out->lease = get_u32(val); /* a duration, not an address */
				break;
			case OPT_SRV_ID:
				if (olen == 4u)
					out->server_id = net_htonl(get_u32(val));
				break;
			default:
				break;
		}
		i += 2u + olen;
	}
	return (out->msg_type != 0u) ? out->msg_type : -1;
}

/* One receive with the socket's timeout; returns the parsed message
 * type of a reply that is ours (matching xid), 0 on timeout, -1 on a
 * foreign/malformed reply (keep waiting). */
static int dhcp_wait_reply(int s, uint32_t xid, const struct net_if *iface, struct dhcp_reply *out)
{
	struct sockaddr_in from;
	socklen_t fromlen = sizeof(from);
	int n = recvfrom(s, dhcp_rx, sizeof(dhcp_rx), (struct sockaddr *)&from, &fromlen);

	if (n < 0)
		return 0; /* timeout */
	int type = dhcp_parse(dhcp_rx, (size_t)n, xid, iface, out);

	return (type > 0) ? type : -1;
}

int eas_dhcp_acquire(struct net_if *iface, struct eas_dhcp_lease *lease)
{
	if (iface == NULL || iface->hwaddr_len == 0)
		return -1;

	/* Unaddressed but up: routes everything out, accepts everything
	 * in -- exactly the state the DISCOVER exchange needs. */
	net_if_set_ipaddr(iface, 0);
	net_if_set_netmask(iface, 0);
	net_if_set_gw(iface, 0);
	net_if_set_up(iface);
	net_if_set_default(iface);

	int s = socket(AF_INET, SOCK_DGRAM, 0);

	if (s < 0)
		return -1;

	struct sockaddr_in local;

	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_port = net_htons(DHCP_CLI_PORT);
	if (bind(s, (const struct sockaddr *)&local, sizeof(local)) != 0) {
		closesocket(s);
		return -1;
	}

	struct timeval tv = {.tv_sec = CONFIG_DHCP_TIMEOUT_MS / 1000u,
			     .tv_usec = (CONFIG_DHCP_TIMEOUT_MS % 1000u) * 1000u};

	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	int rc = -1;
	for (unsigned int attempt = 0; attempt < CONFIG_DHCP_RETRIES && rc != 0; attempt++) {
		uint32_t xid = 0x65A57CA1u ^ (uint32_t)eas_tick_get() ^ (attempt * 0x9E3779B9u);
		struct dhcp_reply offer;

		/* DISCOVER: broadcast flag set, parameter list asks for
		 * mask(1) router(3) dns(6) lease(51). */
		bootp_head(dhcp_tx, 1u /* BOOTREQUEST */, xid, iface);
		uint8_t *p = dhcp_tx + BOOTP_OPTS;
		uint8_t type = MSG_DISCOVER;
		uint8_t params[] = {OPT_SUBNET, OPT_ROUTER, OPT_DNS, OPT_LEASE};
		uint8_t cid[1u + NET_IF_MAX_HWADDR_LEN];

		cid[0] = 1u; /* hardware type: Ethernet */
		memcpy(cid + 1, iface->hwaddr, iface->hwaddr_len);
		p = opt_put(p, OPT_MSG_TYPE, 1u, &type);
		p = opt_put(p, OPT_CLIENT_ID, (uint8_t)(1u + iface->hwaddr_len), cid);
		p = opt_put(p, OPT_PARAM_LIST, sizeof(params), params);
		*p = OPT_END;
		if (dhcp_send(s, dhcp_tx) < 0)
			continue;

		/* OFFER */
		int msg = 0;

		for (;;) {
			msg = dhcp_wait_reply(s, xid, iface, &offer);
			if (msg >= 0)
				break; /* timeout (0) or a reply of ours */
		}
		if (msg != MSG_OFFER)
			continue;

		/* REQUEST (SELECTING): echo the offered address and the
		 * server so a race with another server loses cleanly. */
		bootp_head(dhcp_tx, 1u, xid, iface);
		p = dhcp_tx + BOOTP_OPTS;
		type = MSG_REQUEST;
		uint8_t ip4[4];

		/* Back to wire order: the lease fields hold the stack's
		 * net_htonl() convention; the packet wants big-endian. */
		put_u32(ip4, net_ntohl(offer.yiaddr));
		uint8_t srv4[4];

		put_u32(srv4, net_ntohl(offer.server_id));
		p = opt_put(p, OPT_MSG_TYPE, 1u, &type);
		p = opt_put(p, OPT_REQ_IP, 4u, ip4);
		if (offer.server_id != 0)
			p = opt_put(p, OPT_SRV_ID, 4u, srv4);
		p = opt_put(p, OPT_CLIENT_ID, (uint8_t)(1u + iface->hwaddr_len), cid);
		p = opt_put(p, OPT_PARAM_LIST, sizeof(params), params);
		*p = OPT_END;
		if (dhcp_send(s, dhcp_tx) < 0)
			continue;

		/* ACK (a NAK restarts the whole attempt loop). */
		struct dhcp_reply ack;

		msg = 0;
		for (;;) {
			msg = dhcp_wait_reply(s, xid, iface, &ack);
			if (msg >= 0)
				break;
		}
		if (msg != MSG_ACK)
			continue;

		/* Apply the lease.  All addresses are in the stack's
		 * stored (net_htonl) form -- including the /24 default
		 * for servers that omit option 1. */
		net_if_set_ipaddr(iface, ack.yiaddr);
		net_if_set_netmask(iface, ack.subnet != 0 ? ack.subnet : net_htonl(0xFFFFFF00u));
		if (ack.router != 0)
			net_if_set_gw(iface, ack.router);
		dhcp_dns_learned = ack.dns;
		/* Keep a copy for late consumers (eas_dhcp_last_lease):
		 * the caller may pass lease == NULL (net_config does). */
		dhcp_last_lease.ip = ack.yiaddr;
		dhcp_last_lease.netmask = ack.subnet;
		dhcp_last_lease.gw = ack.router;
		dhcp_last_lease.dns = ack.dns;
		dhcp_last_lease.server_id = ack.server_id;
		dhcp_last_lease.lease_secs = ack.lease;
		dhcp_lease_valid = true;
		if (lease != NULL)
			*lease = dhcp_last_lease;
		rc = 0;
	}

	closesocket(s);
	return rc;
}
