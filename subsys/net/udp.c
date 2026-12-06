/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief UDP layer implementation
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/arch.h>
#include <eas/mm.h>
#include <eas/sys/printk.h>

#include <eas/net/checksum.h>
#include <eas/net/err.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>
#include <eas/net/udp.h>

#include "net.h"
#include "udp.h"

static struct dlist udp_socks = DLIST_INIT(udp_socks);

void udp_init(void)
{
	dlist_init(&udp_socks);
}

struct udp_sock *udp_new(void)
{
	struct udp_sock *sock = eas_calloc(1, sizeof(*sock));
	if (sock == NULL)
		return NULL;
	dlist_node_init(&sock->list_node);
	return sock;
}

void udp_remove(struct udp_sock *sock)
{
	if (sock == NULL)
		return;
	net_lock();
	if (dlist_node_in_list(&sock->list_node))
		dlist_remove(&sock->list_node);
	eas_free(sock);
	net_unlock();
}

bool udp_port_in_use(uint16_t port, uint32_t ip)
{
	struct udp_sock *it;
	dlist_for_each_entry(&udp_socks, it, struct udp_sock, list_node) {
		if (it->local_port == port && (it->local_ip == 0 || ip == 0 || it->local_ip == ip))
			return true;
	}
	return false;
}

net_err_t udp_bind(struct udp_sock *sock, uint32_t ip, uint16_t port)
{
	if (sock == NULL)
		return NET_ERR_ARG;

	net_lock();
	/* Already bound (or bound-and-connected): re-binding would
	 * append the list node a second time and corrupt udp_socks --
	 * refuse like tcp_bind() does. */
	if (dlist_node_in_list(&sock->list_node)) {
		net_unlock();
		return NET_ERR_USE;
	}
	if (port == 0) {
		port = net_ephemeral_port();
		if (port == 0) {
			net_unlock();
			return NET_ERR_USE;
		}
	} else {
		if (udp_port_in_use(port, ip)) {
			net_unlock();
			return NET_ERR_USE;
		}
	}

	sock->local_ip = ip;
	sock->local_port = port;
	dlist_append(&udp_socks, &sock->list_node);
	net_unlock();
	return NET_ERR_OK;
}

net_err_t udp_connect(struct udp_sock *sock, uint32_t ip, uint16_t port)
{
	if (sock == NULL)
		return NET_ERR_ARG;
	net_lock();
	sock->remote_ip = ip;
	sock->remote_port = port;
	sock->flags |= UDP_FLAGS_CONNECTED;
	net_unlock();
	return NET_ERR_OK;
}

void udp_disconnect(struct udp_sock *sock)
{
	if (sock == NULL)
		return;
	net_lock();
	sock->remote_ip = 0;
	sock->remote_port = 0;
	sock->flags &= ~UDP_FLAGS_CONNECTED;
	net_unlock();
}

void udp_recv(struct udp_sock *sock, udp_recv_fn recv, void *arg)
{
	if (sock == NULL)
		return;
	net_lock();
	sock->recv = recv;
	sock->recv_arg = arg;
	net_unlock();
}

net_err_t udp_sendto(struct udp_sock *sock, struct nbuf *nb, uint32_t dst_ip, uint16_t dst_port)
{
	if (sock == NULL || nb == NULL)
		return NET_ERR_ARG;

	if (sock->local_port == 0)
		return NET_ERR_VAL;

	net_lock();

	/* Route once: we need the source IP for the UDP checksum, and
	 * the same interface is passed to ipv4_output to avoid a second
	 * route lookup. */
	struct net_if *iface = NULL;
	uint32_t src_ip = sock->local_ip;
	if (src_ip == 0) {
		iface = ipv4_route(dst_ip);
		if (iface == NULL) {
			net_unlock();
			return NET_ERR_RTE;
		}
		src_ip = iface->ip_addr;
	}

	/* Push the UDP header. */
	struct udp_hdr *udp = nbuf_push(nb, UDP_HDR_LEN);
	if (udp == NULL) {
		net_unlock();
		return NET_ERR_BUF;
	}

	udp->src_port = net_htons(sock->local_port);
	udp->dst_port = net_htons(dst_port);
	udp->len = net_htons((uint16_t)(nb->len));
	udp->chksum = 0;

	/* Compute UDP checksum (optional but we always compute it). */
	udp->chksum = net_chksum_udp(nb, src_ip, dst_ip, (uint16_t)nb->len);

	net_err_t err = ipv4_output(nb, src_ip, dst_ip, IPv4_PROTO_UDP, 0, 0, iface);
	net_unlock();
	return err;
}

net_err_t udp_send(struct udp_sock *sock, struct nbuf *nb)
{
	if (sock == NULL || nb == NULL)
		return NET_ERR_ARG;
	if (!(sock->flags & UDP_FLAGS_CONNECTED))
		return NET_ERR_CONN;
	return udp_sendto(sock, nb, sock->remote_ip, sock->remote_port);
}

void udp_input(struct nbuf *nb, struct net_if *iface, uint32_t src_ip, uint32_t dst_ip)
{
	if (nb == NULL || iface == NULL) {
		nbuf_free(nb);
		return;
	}

	if (nb->len < UDP_HDR_LEN) {
		nbuf_free(nb);
		return;
	}

	struct udp_hdr *udp = nbuf_data(nb, 0);
	if (udp == NULL) {
		nbuf_free(nb);
		return;
	}

	uint16_t dst_port = net_ntohs(udp->dst_port);
	uint16_t src_port = net_ntohs(udp->src_port);
	uint16_t udp_len = net_ntohs(udp->len);

	/* Length sanity: the header claims at least itself and no more
	 * than the datagram actually received.  A shorter claim trims
	 * Ethernet padding; a longer one means a truncated datagram --
	 * undeliverable, drop it. */
	if (udp_len < UDP_HDR_LEN || udp_len > nb->len) {
		nbuf_free(nb);
		return;
	}
	nb->len = udp_len;

	/* Checksum: optional on IPv4/UDP (field 0 = none), but verified
	 * whenever the sender computed one -- a corrupted datagram must
	 * not reach the socket.  Fold test via net_chksum_udp_verify():
	 * comparing a TX-style computed value against the field cannot
	 * work, the sum then includes the field itself. */
	if (udp->chksum != 0 && !net_chksum_udp_verify(nb, src_ip, dst_ip, udp_len)) {
		nbuf_free(nb);
		return;
	}

	/* Strip the UDP header. */
	nbuf_pull(nb, UDP_HDR_LEN);

	/* Find a matching socket, most specific first: a full 4-tuple
	 * (connected) match beats a bound-to-this-IP socket, which
	 * beats a wildcard bind.  A first-match break would let a
	 * wildcard socket created earlier steal every datagram from a
	 * connected one bound to the same port later (BSD/lwIP order
	 * the same way). */
	struct udp_sock *sock;
	struct udp_sock *match = NULL;
	unsigned int best = 0;

	dlist_for_each_entry(&udp_socks, sock, struct udp_sock, list_node) {
		if (sock->local_port != dst_port)
			continue;
		if (sock->local_ip != 0 && sock->local_ip != dst_ip)
			continue;
		if (sock->flags & UDP_FLAGS_CONNECTED) {
			if (sock->remote_port != src_port)
				continue;
			if (sock->remote_ip != src_ip)
				continue;
			match = sock; /* full 4-tuple: unbeatable */
			break;
		}
		unsigned int score = (sock->local_ip == dst_ip) ? 2u : 1u;

		if (score > best) {
			best = score;
			match = sock;
		}
	}

	if (match == NULL || match->recv == NULL) {
		nbuf_free(nb);
		return;
	}

	match->recv(match->recv_arg, match, nb, src_ip, src_port);
}
