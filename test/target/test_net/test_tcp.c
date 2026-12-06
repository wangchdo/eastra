/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "test_tcp" shell command -- TCP handshake tests
 *
 * Two layers:
 *
 *   - A loopback-free unit test (test_tcp_passive_handshake /
 *     test_tcp_data_path) using a fake interface that captures TX'd
 *     segments instead of going to a real driver.  Verifies the
 *     three-way handshake state machine (LISTEN -> SYN_RCVD ->
 *     ESTABLISHED), the accept callback and the data path (tcp_send,
 *     ACK-driven sliding, recv delivery) without hardware.
 *
 *   - Two on-wire TCP runs against host-side peers (requires a NIC
 *     and scripts/test_net_helper.py on the host):
 *       1. eastra as client: tcp_connect() to <peer-ip>:8888,
 *          then tcp_send()/recv data with the host server.
 *       2. eastra as server: tcp_listen() on :9999; a host TCP
 *          client connects (QEMU: via hostfwd to localhost; real
 *          hardware: straight to the board IP) and the accepted
 *          child receives and replies with data.
 *
 *   The peer defaults to the QEMU user-network gateway; on real
 *   hardware pass the PC's address, and tell the helper where the
 *   board lives:
 *
 *   QEMU:  python3 scripts/test_net_helper.py &
 *          cmake --build build/qemu_riscv64 --target qemu
 *          $ test_tcp
 *   cable: python3 scripts/test_net_helper.py --board-ip <board-ip> \
 *              --bind-ip <pc-ip>
 *          $ test_tcp <pc-ip>
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/dlist.h>
#include <eas/net/checksum.h>
#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/prot.h>
#include <eas/net/tcp.h>

/* Internal interface (subsys/net): struct tcp_seg and the retry
 * constants for the timer-driven tests below. */
#include "tcp.h"

#include "test_assert.h"

EAS_TEST_DEFINE_COUNTER();

/* ---- TCP passive handshake (unit, no hardware) -------------------------- */

static struct device tcp_fake_dev;
static struct net_if tcp_fake_if;
static struct nbuf *tcp_tx_capture;
static uint32_t tcp_tx_count;

/* One-shot egress failure injection: the next segment through the
 * capture hook fails (B-class regression: a failed handoff must
 * return the nbuf unpushed, or the retry nests headers). */
static bool test_tcp_tx_fail_next;

/* Retransmissions go out through dev_output (bypassing the capture
 * hook): count them and remember the sequence of the last frame so
 * tests can verify fast retransmit. */
static int test_rtx_count;
static uint32_t test_rtx_seq;

static net_err_t test_fake_dev_output(const struct device *dev, const void *buf, size_t len)
{
	(void)dev;
	(void)len;
	test_rtx_count++;
	if (len >= 28u) {
		const uint8_t *frame = buf;
		test_rtx_seq = ((uint32_t)frame[24] << 24) | ((uint32_t)frame[25] << 16) |
			       ((uint32_t)frame[26] << 8) | frame[27];
	}
	return NET_ERR_OK;
}

static net_err_t tcp_capture_output(struct net_if *iface, struct nbuf *nb, uint32_t dst_ip)
{
	(void)iface;
	(void)dst_ip;
	if (test_tcp_tx_fail_next) {
		test_tcp_tx_fail_next = false;
		return NET_ERR_IF;
	}
	if (tcp_tx_capture != NULL)
		nbuf_free(tcp_tx_capture);
	nbuf_ref(nb);
	tcp_tx_capture = nb;
	tcp_tx_count++;
	nbuf_free(nb);
	return NET_ERR_OK;
}

static void tcp_inject(struct net_if *iface, uint32_t src_ip, uint32_t dst_ip, uint16_t src_port,
		       uint16_t dst_port, uint8_t flags, uint32_t seq, uint32_t ack,
		       const void *payload, size_t plen, uint16_t wnd)
{
	uint16_t tcp_len = (uint16_t)(TCP_HDR_LEN + plen);
	uint16_t ip_len = (uint16_t)(IPv4_HDR_LEN + tcp_len);
	uint16_t frame_len = (uint16_t)(ETH_HDR_LEN + ip_len);

	struct nbuf *nb = nbuf_alloc(0, frame_len);
	TEST_ASSERT_NOT_NULL(nb, "inject nbuf_alloc failed");

	struct eth_hdr *eth = nbuf_put(nb, ETH_HDR_LEN);
	memset(eth->dst, 0x02, ETH_ADDR_LEN);
	memset(eth->src, 0x03, ETH_ADDR_LEN);
	eth->type = net_htons(ETH_TYPE_IPv4);

	struct ipv4_hdr *ip = nbuf_put(nb, IPv4_HDR_LEN);
	ip->ver_ihl = (4u << 4) | 5u;
	ip->tos = 0;
	ip->tot_len = net_htons(ip_len);
	ip->id = 0;
	ip->frag_off = 0;
	ip->ttl = 64;
	ip->proto = IPv4_PROTO_TCP;
	ip->chksum = 0;
	ip->src = src_ip;
	ip->dst = dst_ip;
	ip->chksum = net_chksum_ip(ip, IPv4_HDR_LEN);

	struct tcp_hdr *tcp = nbuf_put(nb, TCP_HDR_LEN);
	tcp->src_port = net_htons(src_port);
	tcp->dst_port = net_htons(dst_port);
	tcp->seq = net_htonl(seq);
	tcp->ack = net_htonl(ack);
	tcp->data_off = (uint8_t)((TCP_HDR_LEN / 4u) << 4);
	tcp->flags = flags;
	tcp->window = net_htons(wnd);
	tcp->urg_ptr = 0;
	tcp->chksum = 0;
	if (plen > 0)
		memcpy(nbuf_put(nb, (uint16_t)plen), payload, plen);

	void *p = nbuf_data(nb, ETH_HDR_LEN + IPv4_HDR_LEN);
	(void)p;
	nbuf_pull(nb, ETH_HDR_LEN + IPv4_HDR_LEN);
	tcp->chksum = net_chksum_tcp(nb, src_ip, dst_ip, tcp_len);
	nbuf_push(nb, ETH_HDR_LEN + IPv4_HDR_LEN);

	net_lock();
	net_ethernet_in(nb, iface);
	net_unlock();
}

/* ---- Shared accept/recv test state -------------------------------------- */

static struct tcp_sock *test_tcp_accepted;
static unsigned int test_tcp_accepts;

static void test_tcp_accept_cb(void *arg, struct tcp_sock *listener, struct tcp_sock *newsock)
{
	(void)arg;
	(void)listener;

	/* One tracked child at a time: an extra connection arriving
	 * before teardown (a peer reconnecting eagerly) would overwrite
	 * the tracked pointer and leak its port forever -- drop it. */
	if (test_tcp_accepted != NULL) {
		tcp_remove(newsock);
		return;
	}
	test_tcp_accepted = newsock;
	test_tcp_accepts++;
}

static char test_tcp_rxbuf[64];
static size_t test_tcp_rxlen;

static bool test_tcp_recv_cb(void *arg, struct tcp_sock *sock, struct nbuf *nb, uint32_t src_ip,
			     uint16_t src_port)
{
	(void)arg;
	(void)sock;
	(void)src_ip;
	(void)src_port;
	size_t n = nb->len;
	if (n > sizeof(test_tcp_rxbuf) - 1)
		n = sizeof(test_tcp_rxbuf) - 1;
	memcpy(test_tcp_rxbuf, nb->payload, n);
	test_tcp_rxbuf[n] = '\0';
	test_tcp_rxlen = n;
	nbuf_free(nb);
	return true;
}

static void test_tcp_reset_cbs(void)
{
	test_tcp_accepted = NULL;
	test_tcp_accepts = 0;
	test_tcp_rxbuf[0] = '\0';
	test_tcp_rxlen = 0;
}

static void test_tcp_passive_handshake(void)
{
	memset(&tcp_fake_dev, 0, sizeof(tcp_fake_dev));
	net_if_add(&tcp_fake_if, &tcp_fake_dev, NULL, NULL, NET_MAKE_IP(192, 168, 99, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&tcp_fake_if);
	tcp_fake_if.link_flags = 0;
	tcp_fake_if.output = tcp_capture_output;

	struct tcp_sock *sock = tcp_new();
	TEST_ASSERT_NOT_NULL(sock, "tcp_new failed");
	TEST_ASSERT_EQ(tcp_listen(sock, NET_MAKE_IP(192, 168, 99, 1), 8080), NET_ERR_OK,
		       "tcp_listen failed");
	tcp_accept(sock, test_tcp_accept_cb, NULL);
	test_tcp_reset_cbs();

	uint32_t peer_ip = NET_MAKE_IP(192, 168, 99, 7);
	uint32_t our_ip = NET_MAKE_IP(192, 168, 99, 1);
	uint16_t peer_port = 5000;

	uint32_t saved_count = tcp_tx_count;
	tcp_inject(&tcp_fake_if, peer_ip, our_ip, peer_port, 8080, TCP_SYN, 1000, 0, NULL, 0,
		   0xFFFF);

	/* LISTEN socket forks a child; parent stays in LISTEN. */
	TEST_ASSERT_EQ(sock->state, (long)TCP_LISTEN, "listener stays LISTEN after SYN");
	TEST_ASSERT_EQ(tcp_tx_count, saved_count + 1, "SYN-ACK emitted");
	TEST_ASSERT_NOT_NULL(tcp_tx_capture, "no SYN-ACK captured");

	/* The child socket is found via the SYN-ACK's ISN: it's the
	 * only socket whose snd_una matches isn.  We can't iterate
	 * tcp_socks (static), so verify indirectly via the captured
	 * SYN-ACK and the final ACK test below. */

	struct nbuf *cap = tcp_tx_capture;
	TEST_ASSERT_GE(cap->len, (long)(IPv4_HDR_LEN + TCP_HDR_LEN), "captured too short");
	struct ipv4_hdr *ip_cap = nbuf_data(cap, 0);
	TEST_ASSERT_EQ(ip_cap->proto, (long)IPv4_PROTO_TCP, "captured proto");
	nbuf_pull(cap, IPv4_HDR_LEN);
	struct tcp_hdr *sa = nbuf_data(cap, 0);
	TEST_ASSERT_EQ(sa->flags, (long)(TCP_SYN | TCP_ACK), "SYN-ACK flags");
	TEST_ASSERT_EQ(net_ntohl(sa->ack), 1001u, "SYN-ACK ack number");
	uint32_t isn = net_ntohl(sa->seq);
	nbuf_push(cap, IPv4_HDR_LEN);

	saved_count = tcp_tx_count;
	tcp_inject(&tcp_fake_if, peer_ip, our_ip, peer_port, 8080, TCP_ACK, 1001, isn + 1, NULL, 0,
		   0xFFFF);

	/* Child transitions to ESTABLISHED and is handed over through
	 * the accept callback, detached from its listener; the listener
	 * itself stays in LISTEN and emits nothing on the final ACK. */
	TEST_ASSERT_EQ(sock->state, (long)TCP_LISTEN, "listener still LISTEN after ACK");
	TEST_ASSERT_EQ(tcp_tx_count, saved_count, "no TX expected on final ACK");
	TEST_ASSERT_EQ(test_tcp_accepts, 1u, "accept callback did not fire exactly once");
	TEST_ASSERT_NOT_NULL(test_tcp_accepted, "accept callback passed no child");
	if (test_tcp_accepted != NULL) {
		TEST_ASSERT_EQ(test_tcp_accepted->state, (long)TCP_ESTABLISHED,
			       "accepted child not ESTABLISHED");
		TEST_ASSERT_EQ((long)(uintptr_t)test_tcp_accepted->parent, 0L,
			       "accepted child still attached to listener");
	}

	if (tcp_tx_capture != NULL) {
		nbuf_free(tcp_tx_capture);
		tcp_tx_capture = NULL;
	}
	tcp_remove(test_tcp_accepted);
	tcp_remove(sock);
	net_if_remove(&tcp_fake_if);
	printk("  tcp passive handshake + accept OK\n");
}

/* Data-path unit test on the fake interface: tcp_send emits a
 * tracked segment, the peer's ACK slides the window and retires it,
 * and peer data reaches the recv callback with an ACK sent back. */
static void test_tcp_data_path(void)
{
	memset(&tcp_fake_dev, 0, sizeof(tcp_fake_dev));
	net_if_add(&tcp_fake_if, &tcp_fake_dev, NULL, NULL, NET_MAKE_IP(192, 168, 99, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&tcp_fake_if);
	tcp_fake_if.link_flags = 0;
	tcp_fake_if.output = tcp_capture_output;

	struct tcp_sock *l = tcp_new();
	TEST_ASSERT_NOT_NULL(l, "tcp_new failed");
	TEST_ASSERT_EQ(tcp_listen(l, NET_MAKE_IP(192, 168, 99, 1), 8080), NET_ERR_OK,
		       "tcp_listen failed");
	tcp_accept(l, test_tcp_accept_cb, NULL);
	tcp_recv(l, test_tcp_recv_cb, NULL); /* children inherit it at fork */
	test_tcp_reset_cbs();

	uint32_t peer_ip = NET_MAKE_IP(192, 168, 99, 7);
	uint32_t our_ip = NET_MAKE_IP(192, 168, 99, 1);
	uint16_t peer_port = 5000;

	/* Handshake (peer ISN 2000); the accept callback yields the child. */
	tcp_inject(&tcp_fake_if, peer_ip, our_ip, peer_port, 8080, TCP_SYN, 2000, 0, NULL, 0,
		   0xFFFF);
	struct nbuf *cap = tcp_tx_capture;
	TEST_ASSERT_NOT_NULL(cap, "no SYN-ACK captured");
	TEST_ASSERT_GE(cap->len, (long)(IPv4_HDR_LEN + TCP_HDR_LEN), "captured too short");
	struct tcp_hdr *sa = nbuf_data(cap, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(sa, "captured too short for TCP header");
	uint32_t isn = net_ntohl(sa->seq);
	tcp_inject(&tcp_fake_if, peer_ip, our_ip, peer_port, 8080, TCP_ACK, 2001, isn + 1, NULL, 0,
		   0xFFFF);

	struct tcp_sock *child = test_tcp_accepted;
	TEST_ASSERT_NOT_NULL(child, "accept callback did not fire");

	/* tcp_send: one tracked data segment on the wire. */
	uint32_t saved_count = tcp_tx_count;
	net_err_t err = tcp_send(child, "ping", 4);
	TEST_ASSERT_EQ(err, NET_ERR_OK, "tcp_send failed");

	cap = tcp_tx_capture;
	TEST_ASSERT_EQ(tcp_tx_count, saved_count + 1, "data segment emitted");
	TEST_ASSERT_NOT_NULL(cap, "no data segment captured");
	struct tcp_hdr *d = nbuf_data(cap, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(d, "captured too short for TCP header");
	TEST_ASSERT_EQ(d->flags, (long)(TCP_ACK | TCP_PSH), "data segment flags");
	TEST_ASSERT_EQ(net_ntohl(d->seq), isn + 1u, "data segment seq");
	TEST_ASSERT_EQ(net_ntohl(d->ack), 2001u, "data segment piggybacked ack");
	void *pl = nbuf_data(cap, (uint16_t)(IPv4_HDR_LEN + TCP_HDR_LEN));
	TEST_ASSERT_NOT_NULL(pl, "no payload captured");
	TEST_ASSERT_EQ(memcmp(pl, "ping", 4), 0, "data segment payload mismatch");
	TEST_ASSERT_EQ(child->snd_nxt, isn + 5u, "snd_nxt advanced past payload");
	TEST_ASSERT_TRUE(!dlist_is_empty(&child->unacked), "data segment tracked for retransmit");

	/* Peer ACK retires the segment: the send window slides. */
	saved_count = tcp_tx_count;
	tcp_inject(&tcp_fake_if, peer_ip, our_ip, peer_port, 8080, TCP_ACK, 2001, isn + 5, NULL, 0,
		   0xFFFF);
	TEST_ASSERT_EQ(tcp_tx_count, saved_count, "no TX expected on pure ACK");
	TEST_ASSERT_EQ(child->snd_una, isn + 5u, "snd_una advanced on ACK");
	TEST_ASSERT_TRUE(dlist_is_empty(&child->unacked), "segment retired on ACK");

	/* Peer data: delivered to the recv callback and acknowledged. */
	saved_count = tcp_tx_count;
	tcp_inject(&tcp_fake_if, peer_ip, our_ip, peer_port, 8080, TCP_ACK | TCP_PSH, 2001, isn + 5,
		   "pong", 4, 0xFFFF);
	TEST_ASSERT_EQ((long)test_tcp_rxlen, 4L, "recv callback did not get the payload");
	TEST_ASSERT_EQ(strcmp(test_tcp_rxbuf, "pong"), 0, "recv payload mismatch");
	TEST_ASSERT_EQ(child->rcv_nxt, 2005u, "rcv_nxt advanced past payload");
	TEST_ASSERT_EQ(tcp_tx_count, saved_count + 1, "no ACK emitted for received data");
	struct tcp_hdr *a = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(a, "captured too short for TCP header");
	TEST_ASSERT_EQ(a->flags, (long)TCP_ACK, "pure ACK flags");
	TEST_ASSERT_EQ(net_ntohl(a->ack), 2005u, "ACK number advanced");

	if (tcp_tx_capture != NULL) {
		nbuf_free(tcp_tx_capture);
		tcp_tx_capture = NULL;
	}
	tcp_remove(child);
	tcp_remove(l);
	net_if_remove(&tcp_fake_if);
	printk("  tcp send/recv data path OK\n");
}

/* ---- TCP on-wire handshake tests ---------------------------------------- */

/* ---- Fake-iface unit tests: RST, fast rtx, ooo, flow control, close ---- */

#define TEST_PEER_IP   NET_MAKE_IP(192, 168, 99, 7)
#define TEST_OUR_IP    NET_MAKE_IP(192, 168, 99, 1)
#define TEST_PEER_PORT 5000u
#define TEST_OUR_PORT  8080u

static struct tcp_sock *test_tcp_listener;
static uint32_t test_tcp_child_isn;

/* Bring the fake interface up and drive one completed 3-way
 * handshake.  Returns the established child; @p peer_wnd is the
 * window the peer advertises (drives our send window). */
static struct tcp_sock *test_tcp_established(uint16_t peer_wnd)
{
	memset(&tcp_fake_dev, 0, sizeof(tcp_fake_dev));
	net_if_add(&tcp_fake_if, &tcp_fake_dev, NULL, NULL, TEST_OUR_IP,
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&tcp_fake_if);
	tcp_fake_if.link_flags = 0;
	tcp_fake_if.output = tcp_capture_output;
	tcp_fake_if.dev_output = test_fake_dev_output;

	test_tcp_listener = tcp_new();
	TEST_ASSERT_NOT_NULL(test_tcp_listener, "tcp_new failed");
	TEST_ASSERT_EQ(tcp_listen(test_tcp_listener, TEST_OUR_IP, TEST_OUR_PORT), NET_ERR_OK,
		       "tcp_listen failed");
	tcp_accept(test_tcp_listener, test_tcp_accept_cb, NULL);
	tcp_recv(test_tcp_listener, test_tcp_recv_cb, NULL);
	test_tcp_reset_cbs();

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_SYN,
		   2000, 0, NULL, 0, peer_wnd);
	struct tcp_hdr *sa = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(sa, "no SYN-ACK captured");
	test_tcp_child_isn = net_ntohl(sa->seq);

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 1, NULL, 0, peer_wnd);
	TEST_ASSERT_NOT_NULL(test_tcp_accepted, "accept callback did not fire");
	TEST_ASSERT_EQ(test_tcp_accepted->state, (long)TCP_ESTABLISHED, "child not established");
	return test_tcp_accepted;
}

/* Tear down what test_tcp_established() brought up. */
static void test_tcp_teardown(struct tcp_sock *child)
{
	if (tcp_tx_capture != NULL) {
		nbuf_free(tcp_tx_capture);
		tcp_tx_capture = NULL;
	}
	tcp_remove(child);
	tcp_remove(test_tcp_listener);
	net_if_remove(&tcp_fake_if);
}

/* Refused delivery is not acknowledged: rcv_nxt holds, the reply
 * re-acks the old edge, and the peer's retransmission delivers once
 * the queue has room.  This is the flow-control backstop -- data is
 * never acked before its owner holds it. */
static int test_tcp_refuse_count;
static char test_refuse_rxbuf[32];
static size_t test_refuse_rxlen;

static bool test_tcp_refuse_cb(void *arg, struct tcp_sock *sock, struct nbuf *nb, uint32_t src_ip,
			       uint16_t src_port)
{
	(void)arg;
	(void)sock;
	(void)src_ip;
	(void)src_port;
	if (test_tcp_refuse_count > 0) {
		test_tcp_refuse_count--;
		return false; /* queue full: refuse, leave nb untouched */
	}
	size_t n = nb->len;

	if (n > sizeof(test_refuse_rxbuf) - 1)
		n = sizeof(test_refuse_rxbuf) - 1;
	memcpy(test_refuse_rxbuf, nb->payload, n);
	test_refuse_rxbuf[n] = '\0';
	test_refuse_rxlen = n;
	nbuf_free(nb);
	return true;
}

static void test_tcp_refused_delivery(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);

	TEST_ASSERT_NOT_NULL(child, "handshake failed");
	tcp_recv(child, test_tcp_refuse_cb, NULL);
	test_tcp_refuse_count = 1;
	test_refuse_rxlen = 0;

	/* Refused: nothing delivered, rcv_nxt holds, old edge re-acked. */
	uint32_t saved = tcp_tx_count;

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_PSH, 2001, test_tcp_child_isn + 1, "XY", 2, 0xFFFF);
	TEST_ASSERT_EQ((long)test_refuse_rxlen, 0L, "refused payload was delivered anyway");
	TEST_ASSERT_EQ(child->rcv_nxt, 2001u, "rcv_nxt moved on refused delivery");
	TEST_ASSERT_EQ(tcp_tx_count, saved + 1, "refused delivery not re-acked");
	struct tcp_hdr *da = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);

	TEST_ASSERT_NOT_NULL(da, "dup-ack capture too short");
	TEST_ASSERT_EQ(net_ntohl(da->ack), 2001u, "refused data was acknowledged anyway");

	/* Peer retransmits; the queue has room now: delivered and acked
	 * at the new edge. */
	saved = tcp_tx_count;
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_PSH, 2001, test_tcp_child_isn + 1, "XY", 2, 0xFFFF);
	TEST_ASSERT_EQ((long)test_refuse_rxlen, 2L, "retransmission not delivered");
	TEST_ASSERT_EQ(strcmp(test_refuse_rxbuf, "XY"), 0, "refused-then-delivered payload wrong");
	TEST_ASSERT_EQ(child->rcv_nxt, 2003u, "rcv_nxt did not advance on acceptance");
	TEST_ASSERT_EQ(tcp_tx_count, saved + 1, "accepted delivery not acked");
	da = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_EQ(net_ntohl(da->ack), 2003u, "ack edge wrong after acceptance");

	test_tcp_teardown(child);
	printk("  tcp refused delivery un-acked OK\n");
}

/* A transient egress failure must not corrupt the re-queued segment:
 * the retry emits a frame with exactly one IP and one TCP header.
 * The small initial window also drives the split path on the retry. */
static void test_tcp_tx_fail_retry(void)
{
	struct tcp_sock *child = test_tcp_established(8);

	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	/* The first egress fails: everything stays queued, nothing out. */
	test_tcp_tx_fail_next = true;
	uint32_t saved = tcp_tx_count;
	net_err_t err = tcp_send(child, "0123456789ABCDEFG", 17);

	TEST_ASSERT_EQ(err, (long)NET_ERR_OK, "tcp_send failed");
	TEST_ASSERT_EQ(tcp_tx_count, saved, "frame escaped the failing egress");

	/* Window update (8 -> 0xFFFF) re-flushes: the split head (8
	 * bytes) and tail (9 bytes) both go out, well-formed. */
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 1, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(tcp_tx_count, saved + 2, "queued data not flushed on window update");
	TEST_ASSERT_EQ(child->snd_nxt, test_tcp_child_isn + 18u, "snd_nxt wrong after flush");

	/* The LAST captured frame is the 9-byte tail: one IP header, one
	 * TCP header, 9 payload bytes -- a nested-header corruption
	 * (the pre-fix bug) would inflate the length and garbage the
	 * fields. */
	struct nbuf *cap = tcp_tx_capture;

	TEST_ASSERT_NOT_NULL(cap, "no tail frame captured");
	TEST_ASSERT_EQ(cap->len, (long)(IPv4_HDR_LEN + TCP_HDR_LEN + 9),
		       "tail frame length wrong (nested headers?)");
	struct tcp_hdr *t = nbuf_data(cap, IPv4_HDR_LEN);

	TEST_ASSERT_NOT_NULL(t, "tail frame too short for TCP header");
	TEST_ASSERT_EQ(net_ntohs(t->src_port), (long)TEST_OUR_PORT, "tail src port");
	TEST_ASSERT_EQ(net_ntohs(t->dst_port), (long)TEST_PEER_PORT, "tail dst port");
	TEST_ASSERT_EQ(net_ntohl(t->seq), test_tcp_child_isn + 9u, "tail seq");
	TEST_ASSERT_EQ(memcmp(nbuf_data(cap, IPv4_HDR_LEN + TCP_HDR_LEN), "89ABCDEFG", 9), 0,
		       "tail payload wrong");

	test_tcp_teardown(child);
	printk("  tcp egress-failure retry clean OK\n");
}

/* An abort during close must drop the closing marker: a stale
 * TCP_FLAGS_CLOSING makes every future close on the socket a
 * silent no-op. */
static void test_tcp_abort_during_close(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);

	TEST_ASSERT_NOT_NULL(child, "handshake failed");
	TEST_ASSERT_EQ(tcp_close(child), (long)NET_ERR_OK, "close failed");
	TEST_ASSERT_EQ(child->state, (long)TCP_FIN_WAIT_1, "FIN_WAIT_1 not entered");

	/* Peer answers the FIN with a RST instead of an ack. */
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_RST,
		   2001, 0, NULL, 0, 0);
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSED, "RST did not abort FIN_WAIT_1");

	/* With the closing marker cleared, close() reports the truth
	 * (no connection); a stale flag would swallow it with OK. */
	TEST_ASSERT_EQ(tcp_close(child), (long)NET_ERR_CONN, "stale closing flag swallowed close");

	test_tcp_teardown(child);
	printk("  tcp abort during close OK\n");
}

/* A RST at the receive edge aborts an established connection. */
static void test_tcp_rst_established(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_RST,
		   2001, test_tcp_child_isn + 1, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSED, "rst did not close");
	TEST_ASSERT_TRUE(dlist_is_empty(&child->unacked), "rst left segments");
	printk("  tcp rst established OK\n");
	test_tcp_teardown(child);
}

/* Active open: a RST acknowledging our SYN refuses the connect
 * (CLOSED); a stale RST is ignored (still SYN_SENT). */
static void test_tcp_rst_syn_sent(void)
{
	memset(&tcp_fake_dev, 0, sizeof(tcp_fake_dev));
	net_if_add(&tcp_fake_if, &tcp_fake_dev, NULL, NULL, TEST_OUR_IP,
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&tcp_fake_if);
	tcp_fake_if.link_flags = 0;
	tcp_fake_if.output = tcp_capture_output;
	tcp_fake_if.dev_output = test_fake_dev_output;

	struct tcp_sock *sock = tcp_new();
	TEST_ASSERT_NOT_NULL(sock, "tcp_new failed");
	TEST_ASSERT_EQ(tcp_bind(sock, 0, 0), NET_ERR_OK, "tcp_bind failed");
	TEST_ASSERT_EQ(tcp_connect(sock, TEST_PEER_IP, TEST_PEER_PORT), NET_ERR_OK,
		       "tcp_connect failed");
	struct tcp_hdr *syn = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(syn, "no SYN captured");
	uint32_t isn = net_ntohl(syn->seq);
	uint16_t lport = sock->local_port;

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, lport, TCP_RST, 999, 0,
		   NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(sock->state, (long)TCP_SYN_SENT, "stale rst closed socket");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, lport, TCP_RST, 1000,
		   isn + 1, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(sock->state, (long)TCP_CLOSED, "refused rst did not close");
	printk("  tcp rst syn-sent OK\n");
	tcp_remove(sock);
	net_if_remove(&tcp_fake_if);
}

/* Segments to a port nobody listens on: ack-carrying segments get a
 * plain RST quoting their ack, others get RST|ACK covering their
 * sequence space; incoming RSTs are never answered. */
static void test_tcp_rst_no_listener(void)
{
	memset(&tcp_fake_dev, 0, sizeof(tcp_fake_dev));
	net_if_add(&tcp_fake_if, &tcp_fake_dev, NULL, NULL, TEST_OUR_IP,
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&tcp_fake_if);
	tcp_fake_if.link_flags = 0;
	tcp_fake_if.output = tcp_capture_output;

	uint32_t saved = tcp_tx_count;
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   999, 50, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(tcp_tx_count, saved + 1, "no rst for refused ack");
	struct tcp_hdr *r = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(r, "nothing captured");
	TEST_ASSERT_EQ(r->flags, (long)TCP_RST, "reply not a rst");
	TEST_ASSERT_EQ(net_ntohl(r->seq), 50u, "rst seq not quoting ack");

	saved = tcp_tx_count;
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_SYN,
		   777, 0, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(tcp_tx_count, saved + 1, "no rst for refused syn");
	r = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(r, "nothing captured");
	TEST_ASSERT_EQ(r->flags, (long)(TCP_RST | TCP_ACK), "rst|ack expected");
	TEST_ASSERT_EQ(net_ntohl(r->ack), 778u, "rst ack wrong");

	saved = tcp_tx_count;
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_RST,
		   888, 0, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(tcp_tx_count, saved, "rst answered with rst");
	printk("  tcp rst no-listener OK\n");
	net_if_remove(&tcp_fake_if);
}

/* Three duplicate acks fast-retransmit the oldest unacked segment
 * without waiting for its deadline. */
static void test_tcp_dup_ack_fast_rtx(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	tcp_send(child, "aaaaaaaa", 8);
	tcp_send(child, "bbbbbbbb", 8);
	uint32_t seq1 = test_tcp_child_isn + 1;
	uint32_t saved = test_rtx_count;

	for (int i = 0; i < 2; i++)
		tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
			   TCP_ACK, 2001, seq1, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(test_rtx_count, saved, "dup acks triggered early rtx");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, seq1, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(test_rtx_count, saved + 1, "fast rtx did not fire");
	TEST_ASSERT_EQ(test_rtx_seq, seq1, "fast rtx resent wrong segment");
	printk("  tcp dup-ack fast rtx OK\n");
	test_tcp_teardown(child);
}

/* Future payload is queued; the gap filler delivers both in order. */
static char test_ooo_log[64];
static size_t test_ooo_len;

static bool test_tcp_ooo_recv_cb(void *arg, struct tcp_sock *sock, struct nbuf *nb, uint32_t src_ip,
				 uint16_t src_port)
{
	(void)arg;
	(void)sock;
	(void)src_ip;
	(void)src_port;
	size_t n = nb->len;
	if (test_ooo_len + n < sizeof(test_ooo_log)) {
		memcpy(test_ooo_log + test_ooo_len, nb->payload, n);
		test_ooo_len += n;
	}
	nbuf_free(nb);
	return true;
}

static void test_tcp_ooo_receive(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");
	test_ooo_len = 0;
	tcp_recv(child, test_tcp_ooo_recv_cb, NULL);

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_PSH, 2005, test_tcp_child_isn + 1, "EEEE", 4, 0xFFFF);
	TEST_ASSERT_EQ((long)test_ooo_len, 0L, "ooo payload delivered early");
	TEST_ASSERT_EQ(child->rcv_nxt, 2001u, "rcv_nxt moved on ooo");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_PSH, 2001, test_tcp_child_isn + 1, "DDDD", 4, 0xFFFF);
	TEST_ASSERT_EQ(test_ooo_len, 8u, "ooo drain lost payload");
	TEST_ASSERT_EQ(memcmp(test_ooo_log, "DDDDEEEE", 8), 0, "ooo order wrong");
	TEST_ASSERT_EQ(child->rcv_nxt, 2009u, "rcv_nxt did not cover both");
	struct tcp_hdr *a = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(a, "no ack captured");
	TEST_ASSERT_EQ(net_ntohl(a->ack), 2009u, "ack did not cover both");
	printk("  tcp ooo receive OK\n");
	test_tcp_teardown(child);
}

/* A FIN riding on an out-of-order segment must survive the ooo
 * queue: the gap filler delivers the payload, then the FIN
 * consumes its sequence number and closes our side (no waiting for
 * the peer's retransmission). */
static void test_tcp_ooo_fin(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);

	TEST_ASSERT_NOT_NULL(child, "handshake failed");
	test_ooo_len = 0;
	tcp_recv(child, test_tcp_ooo_recv_cb, NULL);

	/* The peer's last segment, FIN attached, arrives ahead of the
	 * gap: queued whole -- payload AND the FIN's sequence number. */
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_PSH | TCP_FIN, 2005, test_tcp_child_isn + 1, "EEEE", 4, 0xFFFF);
	TEST_ASSERT_EQ((long)test_ooo_len, 0L, "ooo payload delivered early");
	TEST_ASSERT_EQ(child->state, (long)TCP_ESTABLISHED, "ooo fin changed state");

	/* Gap filler: payload drains in order, the FIN follows it. */
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_PSH, 2001, test_tcp_child_isn + 1, "DDDD", 4, 0xFFFF);
	TEST_ASSERT_EQ(test_ooo_len, 8u, "ooo drain lost payload");
	TEST_ASSERT_EQ(memcmp(test_ooo_log, "DDDDEEEE", 8), 0, "ooo order wrong");
	/* 2001 + 4 + 4 payload + 1 for the FIN */
	TEST_ASSERT_EQ(child->rcv_nxt, 2010u, "ooo fin not consumed");
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSE_WAIT, "ooo fin did not close");

	struct tcp_hdr *a = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);

	TEST_ASSERT_NOT_NULL(a, "no ack captured");
	TEST_ASSERT_EQ(net_ntohl(a->ack), 2010u, "ack did not cover the fin");

	/* Half-close done: our close sends the tracked FIN, the peer's
	 * ack of it lands us in CLOSED. */
	TEST_ASSERT_EQ(tcp_close(child), (long)NET_ERR_OK, "close after ooo fin failed");
	TEST_ASSERT_EQ(child->state, (long)TCP_LAST_ACK, "LAST_ACK not entered");
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2010, test_tcp_child_isn + 2, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSED, "fin ack did not close");
	printk("  tcp ooo fin OK\n");
	test_tcp_teardown(child);
}

/* A small peer window throttles sends; the queue drains (with a
 * split) as acks slide the window. */
static void test_tcp_flow_control(void)
{
	struct tcp_sock *child = test_tcp_established(600);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	char big[1460];
	memset(big, 'x', sizeof(big));
	TEST_ASSERT_EQ(tcp_send(child, big, sizeof(big)), NET_ERR_OK, "tcp_send failed");
	TEST_ASSERT_EQ(tcp_tx_capture->len - IPv4_HDR_LEN - TCP_HDR_LEN, 600u,
		       "first chunk did not fit the window");
	TEST_ASSERT_EQ(child->snd_nxt, test_tcp_child_isn + 601u, "snd_nxt wrong");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 601, NULL, 0, 600);
	TEST_ASSERT_EQ(tcp_tx_capture->len - IPv4_HDR_LEN - TCP_HDR_LEN, 600u,
		       "second chunk wrong");
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 1201, NULL, 0, 600);
	TEST_ASSERT_EQ(tcp_tx_capture->len - IPv4_HDR_LEN - TCP_HDR_LEN, 260u, "tail chunk wrong");
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 1461, NULL, 0, 600);
	TEST_ASSERT_TRUE(dlist_is_empty(&child->unacked), "segments not retired");
	TEST_ASSERT_EQ(child->snd_nxt, test_tcp_child_isn + 1461u, "snd_nxt wrong");
	printk("  tcp flow control OK\n");
	test_tcp_teardown(child);
}

/* Passive close: the peer's FIN -> CLOSE_WAIT, our close() -> FIN
 * (LAST_ACK), the final ack -> CLOSED. */
static void test_tcp_passive_close(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	uint32_t saved = tcp_tx_count;
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_ACK | TCP_FIN, 2001, test_tcp_child_isn + 1, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSE_WAIT, "fin -> close-wait");
	TEST_ASSERT_EQ(child->rcv_nxt, 2002u, "fin did not consume a seq");
	TEST_ASSERT_EQ(tcp_tx_count, saved + 1, "fin not acked");

	TEST_ASSERT_EQ(tcp_close(child), NET_ERR_OK, "tcp_close failed");
	struct tcp_hdr *f = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(f, "no fin captured");
	TEST_ASSERT_EQ(f->flags, (long)(TCP_FIN | TCP_ACK), "fin flags");
	TEST_ASSERT_EQ(net_ntohl(f->seq), test_tcp_child_isn + 1u, "fin seq");
	TEST_ASSERT_EQ(child->state, (long)TCP_LAST_ACK, "close-wait -> last-ack");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2002, test_tcp_child_isn + 2, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSED, "last-ack did not close");
	printk("  tcp passive close OK\n");
	test_tcp_teardown(child);
}

/* Active close: close() -> FIN (fin-wait-1), its ack -> fin-wait-2,
 * the peer's FIN -> time-wait. */
static void test_tcp_active_close(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	TEST_ASSERT_EQ(tcp_close(child), NET_ERR_OK, "tcp_close failed");
	TEST_ASSERT_EQ(child->state, (long)TCP_FIN_WAIT_1, "close -> fin-wait-1");
	struct tcp_hdr *f = nbuf_data(tcp_tx_capture, IPv4_HDR_LEN);
	TEST_ASSERT_NOT_NULL(f, "no fin captured");
	TEST_ASSERT_EQ(f->flags, (long)(TCP_FIN | TCP_ACK), "fin flags");
	TEST_ASSERT_EQ(net_ntohl(f->seq), test_tcp_child_isn + 1u, "fin seq");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 2, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_FIN_WAIT_2, "fin ack -> fin-wait-2");

	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_FIN | TCP_ACK, 2001, test_tcp_child_isn + 2, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_TIME_WAIT, "peer fin -> time-wait");
	printk("  tcp active close OK\n");
	test_tcp_teardown(child);
}

/* ---- Timer-driven paths (deadline surgery + manual tcp_tmr) --------------- */

/* Run one tcp_tmr() pass under the net lock.  The net thread polls
 * the same function every CONFIG_TCP_TMR_INTERVAL_MS (200 ms); the
 * test windows are milliseconds, far below that, so the deadline
 * surgery below is what actually fires (assertions tolerate the net
 * thread racing us to the same outcome). */
static void tcp_tmr_poll(void)
{
	net_lock();
	tcp_tmr();
	net_unlock();
}

/* The tracked head segment of @p sock (asserted non-empty). */
static struct tcp_seg *tcp_unacked_head(struct tcp_sock *sock)
{
	TEST_ASSERT_TRUE(!dlist_is_empty(&sock->unacked), "nothing tracked for retransmit");
	if (dlist_is_empty(&sock->unacked))
		return NULL;
	return dlist_entry(sock->unacked.head.next, struct tcp_seg, node);
}

/* RTO expiry retransmits the oldest unacked segment. */
static void test_tcp_timeout_retx(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	tcp_send(child, "aaaa", 4);
	struct tcp_seg *seg = tcp_unacked_head(child);
	if (seg != NULL) {
		uint32_t saved = test_rtx_count;

		seg->rtx_deadline = eas_tick_get() - 1;
		tcp_tmr_poll();
		TEST_ASSERT_GE(test_rtx_count, saved + 1, "expired deadline did not retransmit");
		TEST_ASSERT_EQ(test_rtx_seq, test_tcp_child_isn + 1u, "wrong segment resent");
	}

	printk("  tcp timeout retransmit OK\n");
	test_tcp_teardown(child);
}

/* Retries exhausted: the connection aborts to CLOSED and drops
 * every tracked segment. */
static void test_tcp_rtx_exhaustion(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	tcp_send(child, "aaaa", 4);
	struct tcp_seg *seg = tcp_unacked_head(child);
	if (seg != NULL) {
		seg->rtx_retries = TCP_DATA_MAX_RETRIES;
		seg->rtx_deadline = eas_tick_get() - 1;
	}
	tcp_tmr_poll();
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSED, "exhausted rtx did not abort");
	TEST_ASSERT_TRUE(dlist_is_empty(&child->unacked), "abort left tracked segments");

	printk("  tcp rtx exhaustion aborts OK\n");
	test_tcp_teardown(child);
}

/* Zero peer window: data stays queued and persist probes sample one
 * byte until the window reopens. */
static void test_tcp_persist_probe(void)
{
	struct tcp_sock *child = test_tcp_established(0 /* peer window closed */);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	tcp_send(child, "pppp", 4);
	TEST_ASSERT_TRUE(!dlist_is_empty(&child->unsent), "data not queued at zero window");

	child->persist_deadline = eas_tick_get() - 1;
	tcp_tmr_poll();

	TEST_ASSERT_NOT_NULL(tcp_tx_capture, "no persist probe emitted");
	if (tcp_tx_capture != NULL) {
		TEST_ASSERT_EQ(tcp_tx_capture->len - IPv4_HDR_LEN - TCP_HDR_LEN, 1,
			       "probe did not sample one byte");
	}
	/* The queued segment itself stays queued until the window opens. */
	TEST_ASSERT_TRUE(!dlist_is_empty(&child->unsent), "queued data vanished");

	printk("  tcp zero-window persist probe OK\n");
	test_tcp_teardown(child);
}

/* TIME_WAIT dwell expires into CLOSED. */
static void test_tcp_time_wait_expiry(void)
{
	struct tcp_sock *child = test_tcp_established(0xFFFF);
	TEST_ASSERT_NOT_NULL(child, "handshake failed");

	TEST_ASSERT_EQ(tcp_close(child), NET_ERR_OK, "tcp_close failed");
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT, TCP_ACK,
		   2001, test_tcp_child_isn + 2, NULL, 0, 0xFFFF);
	tcp_inject(&tcp_fake_if, TEST_PEER_IP, TEST_OUR_IP, TEST_PEER_PORT, TEST_OUR_PORT,
		   TCP_FIN | TCP_ACK, 2001, test_tcp_child_isn + 2, NULL, 0, 0xFFFF);
	TEST_ASSERT_EQ(child->state, (long)TCP_TIME_WAIT, "active close did not reach time-wait");

	child->persist_deadline = eas_tick_get() - 1;
	tcp_tmr_poll();
	TEST_ASSERT_EQ(child->state, (long)TCP_CLOSED, "time-wait did not expire");

	printk("  tcp time-wait expiry OK\n");
	test_tcp_teardown(child);
}

#define TCP_SRV_PORT 8888u
#define TCP_SRV_WAIT 10000u
#define TCP_CLI_PORT 9999u
#define TCP_CLI_WAIT 5000u

static void test_tcp_client_handshake(uint32_t peer_ip)
{
	struct net_if *iface = net_if_default;
	if (iface == NULL) {
		printk("  tcp client handshake: SKIPPED (no network device)\n");
		return;
	}

	/* The peer may not be up yet: a refused connect (RST) aborts the
	 * socket back to CLOSED.  Start over with a *fresh* socket on
	 * every retry, like a real client: a new ephemeral port and a
	 * new ISN avoid confusing the peer (and any middlebox) with a
	 * resurrected 4-tuple whose sequence space no longer matches. */
	struct tcp_sock *sock = NULL;
	for (uint32_t w = 0; w < TCP_SRV_WAIT && (sock == NULL || sock->state != TCP_ESTABLISHED);
	     w += 100) {
		/* The APIs lock internally: a refused connect aborts back to
		 * CLOSED and the next pass starts over with a fresh socket. */
		if (sock != NULL && sock->state == TCP_CLOSED) {
			tcp_remove(sock);
			sock = NULL;
		}
		if (sock == NULL) {
			sock = tcp_new();
			if (sock != NULL) {
				tcp_bind(sock, 0, 0);
				tcp_connect(sock, peer_ip, TCP_SRV_PORT);
			}
		}
		eas_thread_sleep(100);
	}
	TEST_ASSERT_NOT_NULL(sock, "client socket lost");
	TEST_ASSERT_EQ(sock->state, (long)TCP_ESTABLISHED,
		       "client handshake did not complete (peer server up?)");

	/* Data both ways: we send, the host server echoes a reply. */
	tcp_recv(sock, test_tcp_recv_cb, NULL);
	test_tcp_reset_cbs();

	net_err_t serr = tcp_send(sock, "hello eastra tcp", sizeof("hello eastra tcp") - 1u);
	TEST_ASSERT_EQ(serr, NET_ERR_OK, "tcp_send failed");

	for (uint32_t w = 0; w < TCP_SRV_WAIT && test_tcp_rxlen == 0; w += 50)
		eas_thread_sleep(50);
	TEST_ASSERT_EQ((long)test_tcp_rxlen, 4L, "no reply from host server");
	TEST_ASSERT_EQ(strcmp(test_tcp_rxbuf, "pong"), 0, "unexpected reply payload");

	/* Graceful close (active side): FIN, the host's FIN back, then
	 * TIME_WAIT until the quiet period expires. */
	TEST_ASSERT_EQ(tcp_close(sock), NET_ERR_OK, "tcp_close failed");
	for (uint32_t w = 0; w < 8000 && sock->state != TCP_CLOSED; w += 100)
		eas_thread_sleep(100);
	TEST_ASSERT_EQ(sock->state, (long)TCP_CLOSED, "close did not complete");

	tcp_remove(sock);
	printk("  tcp client handshake + send/recv/close OK (peer %u.%u.%u.%u:%u)\n",
	       NET_IP4_OCTET0(peer_ip), NET_IP4_OCTET1(peer_ip), NET_IP4_OCTET2(peer_ip),
	       NET_IP4_OCTET3(peer_ip), TCP_SRV_PORT);
}

static void test_tcp_server_handshake(void)
{
	struct net_if *iface = net_if_default;
	if (iface == NULL) {
		printk("  tcp server handshake: SKIPPED (no network device)\n");
		return;
	}

	struct tcp_sock *sock = tcp_new();
	TEST_ASSERT_NOT_NULL(sock, "tcp_new failed");
	TEST_ASSERT_EQ(tcp_listen(sock, 0, TCP_CLI_PORT), NET_ERR_OK, "tcp_listen failed");
	tcp_accept(sock, test_tcp_accept_cb, NULL);
	tcp_recv(sock, test_tcp_recv_cb, NULL); /* children inherit it at fork */
	test_tcp_reset_cbs();

	/* Wait for the host client to connect: the accept callback hands
	 * us the established, detached child; its data then arrives. */
	for (uint32_t w = 0; w < TCP_CLI_WAIT && test_tcp_accepted == NULL; w += 50)
		eas_thread_sleep(50);
	TEST_ASSERT_NOT_NULL(test_tcp_accepted,
			     "accept callback did not fire (host client on :9999?)");
	if (test_tcp_accepted != NULL) {
		TEST_ASSERT_EQ(test_tcp_accepts, 1u, "more than one accept");
		TEST_ASSERT_EQ(test_tcp_accepted->state, (long)TCP_ESTABLISHED,
			       "accepted child not ESTABLISHED");
	}

	for (uint32_t w = 0; w < TCP_CLI_WAIT && test_tcp_rxlen == 0; w += 50)
		eas_thread_sleep(50);
	TEST_ASSERT_EQ((long)test_tcp_rxlen, (long)(sizeof("ping-from-host") - 1),
		       "no data from host client");
	TEST_ASSERT_EQ(strcmp(test_tcp_rxbuf, "ping-from-host"), 0, "unexpected payload");

	/* Listener keeps serving while the accepted child replies. */
	TEST_ASSERT_EQ(sock->state, (long)TCP_LISTEN,
		       "listener should stay LISTEN after server handshake");

	if (test_tcp_accepted != NULL) {
		net_err_t err = tcp_send(test_tcp_accepted, "pong-from-guest",
					 (uint16_t)(sizeof("pong-from-guest") - 1));
		TEST_ASSERT_EQ(err, NET_ERR_OK, "tcp_send on accepted child failed");
		eas_thread_sleep(500); /* let the reply drain */

		/* Graceful close (passive side): the host's FIN put us in
		 * CLOSE_WAIT; our FIN completes once the host acks it. */
		TEST_ASSERT_EQ(tcp_close(test_tcp_accepted), NET_ERR_OK, "tcp_close failed");
		for (uint32_t w = 0; w < 5000 && test_tcp_accepted->state != TCP_CLOSED; w += 100)
			eas_thread_sleep(100);
		TEST_ASSERT_EQ(test_tcp_accepted->state, (long)TCP_CLOSED,
			       "close did not complete");

		tcp_remove(test_tcp_accepted);
	}
	tcp_remove(sock);
	printk("  tcp server handshake + accept/send/recv/close OK (guest :%u)\n", TCP_CLI_PORT);
}

static void test_tcp_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	/* On-wire peer: the QEMU user-network gateway by default, the
	 * Pi's address on a direct cable. */
	uint32_t peer_ip = NET_MAKE_IP(10, 0, 2, 2);

	if (argc > 2 || (argc == 2 && !ipv4_parse(argv[1], &peer_ip))) {
		printk("usage: test_tcp [a.b.c.d]\n");
		return;
	}

	EAS_TEST_RESET();

	printk("\n[test_tcp] running TCP tests...\n");

	test_tcp_passive_handshake();
	test_tcp_data_path();
	test_tcp_rst_established();
	test_tcp_rst_syn_sent();
	test_tcp_rst_no_listener();
	test_tcp_dup_ack_fast_rtx();
	test_tcp_ooo_receive();
	test_tcp_ooo_fin();
	test_tcp_flow_control();
	test_tcp_refused_delivery();
	test_tcp_tx_fail_retry();
	test_tcp_abort_during_close();

	test_tcp_passive_close();
	test_tcp_active_close();
	test_tcp_timeout_retx();
	test_tcp_rtx_exhaustion();
	test_tcp_persist_probe();
	test_tcp_time_wait_expiry();
	test_tcp_client_handshake(peer_ip);
	test_tcp_server_handshake();

	if (EAS_TEST_FAILURES() == 0)
		printk("\n[test_tcp] ALL PASSED\n");
	else
		printk("\n[test_tcp] %d FAILURE(S)\n", EAS_TEST_FAILURES());
}

EAS_SHELL_CMD_ADD(test_tcp, test_tcp_cmd, "run TCP handshake/data tests [a.b.c.d]");
