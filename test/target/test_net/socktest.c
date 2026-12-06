/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "socktcp" / "sockudp" / "sockpoll" shell commands -- socket API tests
 *
 * The socket-layer twin of the raw-API test_tcp/test_udp commands,
 * speaking the same host-side peers (scripts/test_net_helper.py):
 *
 *   1. socktcp: eastra connects to <peer-ip>:8888, sends "hello
 *      eastra tcp" and expects the helper server's "pong"; then
 *      listens on :9999, accepts the helper client, echoes
 *      "pong-from-guest" for its "ping-from-host".
 *   2. sockudp: sends three datagrams of increasing size to the
 *      host echo server on :7777 and verifies each comes back.
 *   3. sockpoll: non-blocking surface -- O_NONBLOCK connect
 *      (EINPROGRESS) completed via poll(POLLOUT), -EAGAIN recv,
 *      SO_RCVTIMEO, poll(POLLIN) and select() read/write readiness.
 *
 * Start the helper first; the commands block on the socket calls
 * (that is the API under test).
 *
 *   cable: python3 scripts/test_net_helper.py --board-ip <board-ip> \
 *              --bind-ip <pc-ip>
 *          $ socktcp <pc-ip>
 *          $ sockudp <pc-ip>
 *          $ sockpoll <pc-ip>
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/socket.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#ifdef CONFIG_NET_SOCKET

#define TCP_SRV_PORT  8888u /* host server (we connect as client)  */
#define OUR_CLI_PORT  9999u /* our listen port (host client hits)  */
#define UDP_ECHO_PORT 7777u /* host udp echo server                */

/* ---- shared helpers ------------------------------------------------------ */

static int sock_fill_addr(struct sockaddr_in *in, uint32_t ip, uint16_t port)
{
	memset(in, 0, sizeof(*in));
	in->sin_family = AF_INET;
	in->sin_port = net_htons(port);
	in->sin_addr.s_addr = ip;
	return sizeof(*in);
}

/* TCP may deliver short reads: pull exactly @p len bytes. */
static int sock_recv_exact(int s, void *buf, size_t len)
{
	size_t got = 0;

	while (got < len) {
		int n = recv(s, (uint8_t *)buf + got, len - got);

		if (n < 0)
			return n;
		if (n == 0)
			break;
		got += (size_t)n;
	}
	return (got == len) ? 0 : -EIO;
}

static void sock_perr(const char *what, int err)
{
	printk("  FAIL: %s: %d\n", what, err);
}

/* ---- socktcp ------------------------------------------------------------- */

static void socktcp_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	uint32_t peer_ip = NET_MAKE_IP(10, 0, 2, 2);
	static const char hello[] = "hello eastra tcp";
	static const char pong[] = "pong";
	static const char ping_host[] = "ping-from-host";
	static const char pong_guest[] = "pong-from-guest";
	char buf[64];
	int s, c, l;

	(void)self;

	if (argc > 2 || (argc == 2 && !ipv4_parse(argv[1], &peer_ip))) {
		printk("usage: socktcp [a.b.c.d]\n");
		return;
	}
	printk("\n[socktcp] client: %u.%u.%u.%u:%u\n", NET_IP4_OCTET0(peer_ip),
	       NET_IP4_OCTET1(peer_ip), NET_IP4_OCTET2(peer_ip), NET_IP4_OCTET3(peer_ip),
	       TCP_SRV_PORT);

	/* ---- client: connect, send, expect the echo back ---- */
	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0) {
		sock_perr("socket", s);
		return;
	}
	{
		struct sockaddr_in dst;
		int alen = sock_fill_addr(&dst, peer_ip, TCP_SRV_PORT);
		int rc = connect(s, (struct sockaddr *)&dst, (socklen_t)alen);

		if (rc < 0) {
			sock_perr("connect (helper running?)", rc);
			closesocket(s);
			return;
		}
	}
	{
		int sent = send(s, hello, sizeof(hello) - 1);

		if (sent != (int)(sizeof(hello) - 1)) {
			sock_perr("send", sent);
			closesocket(s);
			return;
		}
	}
	if (sock_recv_exact(s, buf, sizeof(pong) - 1) < 0 || memcmp(buf, pong, sizeof(pong) - 1)) {
		sock_perr("recv (expected \"pong\")", -EIO);
		closesocket(s);
		return;
	}
	printk("  client send/recv OK (peer replied \"pong\")\n");
	{
		int rc = closesocket(s);

		if (rc < 0) {
			sock_perr("closesocket", rc);
			return;
		}
	}

	/* ---- server: accept the host client, echo its payload ---- */
	l = socket(AF_INET, SOCK_STREAM, 0);
	{
		struct sockaddr_in any;
		int alen = sock_fill_addr(&any, 0, OUR_CLI_PORT);
		int rc = l < 0 ? l : bind(l, (struct sockaddr *)&any, (socklen_t)alen);

		if (rc >= 0)
			rc = listen(l, 1);
		if (rc < 0) {
			sock_perr("bind/listen", rc);
			if (l >= 0)
				closesocket(l);
			return;
		}
	}

	printk("  server: waiting for host client on :%u\n", OUR_CLI_PORT);
	c = accept(l, NULL, NULL);
	if (c < 0) {
		sock_perr("accept", c);
		closesocket(l);
		return;
	}
	if (sock_recv_exact(c, buf, sizeof(ping_host) - 1) < 0 ||
	    memcmp(buf, ping_host, sizeof(ping_host) - 1)) {
		sock_perr("recv (expected \"ping-from-host\")", -EIO);
	} else {
		int sent = send(c, pong_guest, sizeof(pong_guest) - 1);

		if (sent != (int)(sizeof(pong_guest) - 1))
			sock_perr("send", sent);
		else
			printk("  server accept/recv/send OK\n");
	}

	/* The host client closes first: our recv drains to 0. */
	{
		int n = recv(c, buf, sizeof(buf));

		printk("  server: peer close%s\n", n == 0 ? " OK (recv 0)" : " ??");
	}
	closesocket(c);
	closesocket(l);
	printk("[socktcp] done\n");
}

/* ---- sockudp ------------------------------------------------------------- */

#define UDP_TRIES 3u

static void sockudp_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	static const char *msgs[UDP_TRIES] = {
		"hello eastra udp",
		"a somewhat longer datagram payload, padded to exercise the copy path "
		"beyond one lookahead window 0123456789 0123456789 0123456789",
		"x",
	};
	uint32_t peer_ip = NET_MAKE_IP(10, 0, 2, 2);
	char buf[256];
	int s;

	(void)self;

	if (argc > 2 || (argc == 2 && !ipv4_parse(argv[1], &peer_ip))) {
		printk("usage: sockudp [a.b.c.d]\n");
		return;
	}

	s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0) {
		sock_perr("socket", s);
		return;
	}

	printk("\n[sockudp] echo to %u.%u.%u.%u:%u\n", NET_IP4_OCTET0(peer_ip),
	       NET_IP4_OCTET1(peer_ip), NET_IP4_OCTET2(peer_ip), NET_IP4_OCTET3(peer_ip),
	       UDP_ECHO_PORT);

	for (uint32_t i = 0; i < UDP_TRIES; i++) {
		size_t len = strlen(msgs[i]);
		struct sockaddr_in dst, src;
		socklen_t slen = sizeof(src);
		int sent, got;

		{
			int alen = sock_fill_addr(&dst, peer_ip, UDP_ECHO_PORT);

			sent = sendto(s, msgs[i], len, (struct sockaddr *)&dst, (socklen_t)alen);
		}
		if (sent != (int)len) {
			sock_perr("sendto", sent);
			closesocket(s);
			return;
		}
		got = recvfrom(s, buf, sizeof(buf), (struct sockaddr *)&src, &slen);
		if (got != (int)len || memcmp(buf, msgs[i], len) != 0) {
			printk("  FAIL: echo %u: got %d bytes\n", i, got);
			closesocket(s);
			return;
		}
		printk("  echo %u OK (%d bytes from %u.%u.%u.%u:%u)\n", i, got,
		       NET_IP4_OCTET0(src.sin_addr.s_addr), NET_IP4_OCTET1(src.sin_addr.s_addr),
		       NET_IP4_OCTET2(src.sin_addr.s_addr), NET_IP4_OCTET3(src.sin_addr.s_addr),
		       net_ntohs(src.sin_port));
	}

	closesocket(s);
	printk("[sockudp] done\n");
}

/* ---- sockpoll ------------------------------------------------------------ */

/*
 * Exercises the non-blocking / multiplexing surface against the same
 * helper server: O_NONBLOCK (EAGAIN), SO_RCVTIMEO, poll() readiness,
 * select() writability and a non-blocking connect's EINPROGRESS.
 */
static void sockpoll_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	static const char hello[] = "hello eastra tcp";
	static const char pong[] = "pong";
	uint32_t peer_ip = NET_MAKE_IP(10, 0, 2, 2);
	char buf[64];
	int s, rc;

	(void)self;

	if (argc > 2 || (argc == 2 && !ipv4_parse(argv[1], &peer_ip))) {
		printk("usage: sockpoll [a.b.c.d]\n");
		return;
	}

	/* ---- non-blocking connect: EINPROGRESS, poll for writability ---- */
	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0) {
		sock_perr("socket", s);
		return;
	}
	rc = fcntl(s, F_SETFL, O_NONBLOCK);
	if (rc < 0) {
		sock_perr("fcntl F_SETFL", rc);
		closesocket(s);
		return;
	}
	{
		struct sockaddr_in dst;
		struct pollfd pfd;
		int alen = sock_fill_addr(&dst, peer_ip, TCP_SRV_PORT);

		rc = connect(s, (struct sockaddr *)&dst, (socklen_t)alen);
		if (rc == -EINPROGRESS) {
			printk("  connect: EINPROGRESS (expected)\n");
		} else if (rc < 0) {
			sock_perr("connect (helper running?)", rc);
			closesocket(s);
			return;
		}

		pfd.fd = s;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		rc = poll(&pfd, 1, 3000);
		if (rc < 0 || !(pfd.revents & POLLOUT)) {
			sock_perr("poll POLLOUT (handshake)", rc);
			closesocket(s);
			return;
		}
		printk("  poll POLLOUT OK (handshake done)\n");
	}

	/* ---- non-blocking recv on a silent socket: -EAGAIN ---- */
	rc = recv(s, buf, sizeof(buf));
	if (rc != -EAGAIN) {
		printk("  FAIL: non-blocking recv: %d (expected -EAGAIN)\n", rc);
		closesocket(s);
		return;
	}
	printk("  non-blocking recv EAGAIN OK\n");

	/* ---- SO_RCVTIMEO: bounded wait instead of forever ---- */
	{
		struct timeval tv = {.tv_sec = 0, .tv_usec = 300 * 1000};

		rc = setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		if (rc < 0) {
			sock_perr("setsockopt SO_RCVTIMEO", rc);
			closesocket(s);
			return;
		}
	}
	rc = recv(s, buf, sizeof(buf));
	if (rc != -EAGAIN) {
		printk("  FAIL: timed recv: %d (expected -EAGAIN)\n", rc);
		closesocket(s);
		return;
	}
	printk("  SO_RCVTIMEO recv EAGAIN OK\n");

	/* ---- send non-blocking, poll POLLIN, select write-ready ---- */
	rc = send(s, hello, sizeof(hello) - 1);
	if (rc != (int)(sizeof(hello) - 1)) {
		sock_perr("send", rc);
		closesocket(s);
		return;
	}
	{
		struct pollfd pfd;
		fd_set rfds, wfds;
		struct timeval tv = {.tv_sec = 3, .tv_usec = 0};

		pfd.fd = s;
		pfd.events = POLLIN;
		pfd.revents = 0;
		rc = poll(&pfd, 1, 3000);
		if (rc < 0 || !(pfd.revents & POLLIN)) {
			sock_perr("poll POLLIN (peer pong)", rc);
			closesocket(s);
			return;
		}

		FD_ZERO(&rfds);
		FD_ZERO(&wfds);
		FD_SET(s, &rfds);
		FD_SET(s, &wfds);
		rc = select(s + 1, &rfds, &wfds, NULL, &tv);
		if (rc < 0 || !FD_ISSET(s, &rfds) || !FD_ISSET(s, &wfds)) {
			sock_perr("select read+write ready", rc);
			closesocket(s);
			return;
		}
	}

	rc = recv(s, buf, sizeof(pong) - 1);
	if (rc != (int)(sizeof(pong) - 1) || memcmp(buf, pong, sizeof(pong) - 1) != 0) {
		sock_perr("recv pong", rc);
		closesocket(s);
		return;
	}
	printk("  poll/select + data OK (peer replied \"pong\")\n");

	{
		int flags = fcntl(s, F_GETFL, 0);

		if (flags < 0 || !(flags & O_NONBLOCK)) {
			printk("  FAIL: F_GETFL: %d\n", flags);
			closesocket(s);
			return;
		}
	}
	closesocket(s);
	printk("[sockpoll] done\n");
}

EAS_SHELL_CMD_ADD(socktcp, socktcp_cmd, "socket TCP tests [a.b.c.d]");
EAS_SHELL_CMD_ADD(sockudp, sockudp_cmd, "socket UDP echo tests [a.b.c.d]");
EAS_SHELL_CMD_ADD(sockpoll, sockpoll_cmd, "socket poll/nonblocking tests [a.b.c.d]");

#endif /* CONFIG_NET_SOCKET */
