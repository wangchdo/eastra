/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DNS resolver client (RFC 1035, A records only)
 *
 * A socket-level consumer per the lib/ doctrine: one UDP query to
 * port 53, one reply.  The server comes from CONFIG_DNS_SERVER when
 * set, from the DHCP lease otherwise; the board is a stub resolver,
 * not a recursive one -- it asks the configured server to do the
 * walking and takes the first A record it gets back.
 *
 * All multi-byte fields are read BYTE-WISE: the DNS payload lands
 * 2 bytes past a 4-byte boundary (14+20+8 header), same as BOOTP.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/config.h>
#include <eas/net/dhcp.h>
#include <eas/net/dns.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/socket.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#define DNS_PORT CONFIG_DNS_PORT

/* DNS header (12 bytes) + one question (max label run) */
#define DNS_QUERY_MAX 96u
/* RFC 1035 traditional maximum over UDP */
#define DNS_REPLY_MAX 512u

/* Header field offsets */
enum {
	DNS_ID = 0,
	DNS_FLAGS = 2,
	DNS_QDCOUNT = 4,
	DNS_ANCOUNT = 6,
	DNS_NSCOUNT = 8,
	DNS_ARCOUNT = 10,
};

#define DNS_FLAG_QR    0x8000u /* response */
#define DNS_RCODE_MASK 0x000Fu

#define DNS_TYPE_A     1u
#define DNS_TYPE_CNAME 5u
#define DNS_CLASS_IN   1u

/* Single-threaded resolve: static frames keep them off small
 * thread stacks. */
static uint8_t dns_tx[DNS_QUERY_MAX];
static uint8_t dns_rx[DNS_REPLY_MAX];

/* Pick the server: explicit config first, DHCP lease fallback. */
static uint32_t dns_server(void)
{
#ifdef CONFIG_DNS_SERVER
	/* ipv4_parse lives in ipv4.c (not exported for lib use); the
	 * Kconfig string is a dotted quad, parsed here byte-wise. */
	const char *s = CONFIG_DNS_SERVER;
	uint32_t ip = 0;

	for (unsigned int field = 0; field < 4; field++) {
		unsigned int v = 0;
		unsigned int digits = 0;

		while (*s >= '0' && *s <= '9') {
			v = v * 10u + (unsigned int)(*s++ - '0');
			if (++digits > 3 || v > 255)
				return 0;
		}
		if (digits == 0)
			return 0;
		ip = (ip << 8) | v;
		if (field < 3 && *s != '.')
			return 0;
		if (field < 3)
			s++;
	}
	if (*s != '\0')
		return 0;
	if (ip != 0)
		return net_htonl(ip);
#endif
	return eas_dhcp_dns_server();
}

/* Encode a dotted hostname as DNS QNAME labels; returns the offset
 * past the root label, or 0 when the name is malformed/too long for
 * @p cap bytes at the destination (the caller reserves tail room for
 * QTYPE/QCLASS, so the RFC's 254-byte domain limit never outruns
 * the fixed dns_tx buffer). */
static size_t qname_encode(uint8_t *p, const char *name, size_t cap)
{
	size_t off = 0;

	while (*name != '\0') {
		const char *dot = strchr(name, '.');
		size_t len = dot ? (size_t)(dot - name) : strlen(name);

		if (len == 0 || len > 63 || off + 1u + len + 1u > cap)
			return 0;
		p[off++] = (uint8_t)len;
		memcpy(p + off, name, len);
		off += len;
		name += len;
		if (dot)
			name++;
	}
	p[off++] = 0; /* root label */
	return off;
}

static uint16_t get_u16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_u32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Skip a (possibly compressed) domain name; returns the offset past
 * it, or 0 when the record is truncated. */
static size_t skip_name(const uint8_t *msg, size_t len, size_t off)
{
	while (off < len) {
		uint8_t b = msg[off];

		if (b == 0)
			return off + 1; /* root */
		if ((b & 0xC0u) == 0xC0u) {
			if (off + 2 > len)
				return 0;
			return off + 2; /* compression pointer: fixed width */
		}
		off += 1u + b; /* label: length byte + data */
	}
	return 0;
}

/* Parse the reply: validate the header identity, walk past the
 * question section, and extract the first A record's address.
 * Returns 0 on success (with @p ip set), -1 on any failure. */
static int dns_parse(const uint8_t *msg, size_t len, uint16_t id, size_t qlen, uint32_t *ip)
{
	if (len < DNS_ANCOUNT + 2u)
		return -1;
	if (get_u16(msg + DNS_ID) != id)
		return -1;
	if ((get_u16(msg + DNS_FLAGS) & DNS_FLAG_QR) == 0)
		return -1; /* not a response */
	if ((get_u16(msg + DNS_FLAGS) & DNS_RCODE_MASK) != 0)
		return -1; /* server error (NXDOMAIN etc.) */
	if (get_u16(msg + DNS_ANCOUNT) == 0)
		return -1;

	/* Walk the answer section (past the echoed question:
	 * header + QNAME + QTYPE(2) + QCLASS(2)). */
	size_t off = 12 + qlen + 4u;
	unsigned int answers = get_u16(msg + DNS_ANCOUNT);

	for (unsigned int i = 0; i < answers && off < len; i++) {
		off = skip_name(msg, len, off);
		if (off == 0 || off + 10u > len)
			return -1;
		uint16_t type = get_u16(msg + off);
		uint16_t rdclass = get_u16(msg + off + 2);
		uint16_t rdlen = get_u16(msg + off + 8);

		off += 10u;
		if (off + rdlen > len)
			return -1;
		if (type == DNS_TYPE_A && rdclass == DNS_CLASS_IN && rdlen == 4u) {
			/* Wire order -> the stack's net_htonl convention,
			 * same fix as the DHCP client needed. */
			*ip = net_htonl(get_u32(msg + off));
			return 0;
		}
		off += rdlen; /* skip CNAME and anything else */
	}
	return -1; /* no A record among the answers */
}

int eas_dns_resolve(const char *name, uint32_t *ip)
{
	if (name == NULL || ip == NULL)
		return -1;

	/* IP literal: "192.168.10.1" resolves without a query.  Every
	 * caller benefits (httpget with a dotted-quad URL, sntp with
	 * a numeric server, ...). */
	{
		uint32_t lit = 0;
		const char *s = name;
		bool ok = true;

		for (unsigned int field = 0; field < 4 && ok; field++) {
			unsigned int v = 0;
			unsigned int digits = 0;

			while (*s >= '0' && *s <= '9') {
				v = v * 10u + (unsigned int)(*s++ - '0');
				if (++digits > 3 || v > 255) {
					ok = false;
					break;
				}
			}
			if (digits == 0) {
				ok = false;
				break;
			}
			lit = (lit << 8) | v;
			if (field < 3) {
				if (*s != '.') {
					ok = false;
					break;
				}
				s++;
			}
		}
		if (ok && *s == '\0') {
			*ip = net_htonl(lit);
			return 0;
		}
		/* not a dotted quad: fall through to the real query */
	}

	uint32_t server = dns_server();

	if (server == 0)
		return -1;

	/* Build the query once: header + QNAME + QTYPE(A) + QCLASS(IN).
	 * The QNAME capacity leaves the 4 trailing option bytes inside
	 * DNS_QUERY_MAX (qname_encode fails rather than overrun). */
	uint16_t id = (uint16_t)(0xD35Bu ^ (uint32_t)eas_tick_get());
	size_t qlen = qname_encode(dns_tx + 12, name, sizeof(dns_tx) - 12u - 4u);

	if (qlen == 0 || 12 + qlen + 4u > DNS_QUERY_MAX)
		return -1;
	memset(dns_tx, 0, 12);
	dns_tx[DNS_ID] = (uint8_t)(id >> 8);
	dns_tx[DNS_ID + 1] = (uint8_t)id;
	dns_tx[DNS_FLAGS] = 0x01; /* RD (recursion desired) */
	dns_tx[DNS_QDCOUNT + 1] = 1;
	/* QTYPE = A */
	dns_tx[12 + qlen] = 0;
	dns_tx[12 + qlen + 1] = DNS_TYPE_A;
	/* QCLASS = IN */
	dns_tx[12 + qlen + 2] = 0;
	dns_tx[12 + qlen + 3] = DNS_CLASS_IN;
	size_t txlen = 12 + qlen + 4u;

	int s = socket(AF_INET, SOCK_DGRAM, 0);

	if (s < 0)
		return -1;

	struct sockaddr_in dst;

	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = net_htons(DNS_PORT);
	dst.sin_addr.s_addr = server;

	struct timeval tv = {.tv_sec = CONFIG_DNS_TIMEOUT_MS / 1000u,
			     .tv_usec = (CONFIG_DNS_TIMEOUT_MS % 1000u) * 1000u};

	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	int rc = -1;
	for (unsigned int attempt = 0; attempt < CONFIG_DNS_RETRIES && rc != 0; attempt++) {
		if (sendto(s, dns_tx, txlen, (const struct sockaddr *)&dst, sizeof(dst)) < 0)
			continue;

		struct sockaddr_in from;
		socklen_t fromlen = sizeof(from);
		int n = recvfrom(s, dns_rx, sizeof(dns_rx), (struct sockaddr *)&from, &fromlen);

		if (n <= 0)
			continue; /* timeout or error */
		/* Only the queried server may answer: a stray datagram on
		 * the ephemeral port would otherwise resolve through. */
		if (from.sin_addr.s_addr != dst.sin_addr.s_addr)
			continue;
		if (dns_parse(dns_rx, (size_t)n, id, qlen, ip) == 0)
			rc = 0;
	}

	closesocket(s);
	return rc;
}

/* ---- "lookup" shell command ----------------------------------------- */

static void dns_lookup_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc != 2) {
		printk("usage: lookup <hostname>\n");
		return;
	}

	uint32_t ip;

	if (eas_dns_resolve(argv[1], &ip) != 0) {
		printk("lookup: %s: no answer\n", argv[1]);
		return;
	}
	printk("lookup: %s -> %u.%u.%u.%u\n", argv[1], NET_IP4_OCTET0(ip), NET_IP4_OCTET1(ip),
	       NET_IP4_OCTET2(ip), NET_IP4_OCTET3(ip));
}

EAS_SHELL_CMD_ADD(lookup, dns_lookup_cmd, "resolve a hostname to an IPv4 address");
