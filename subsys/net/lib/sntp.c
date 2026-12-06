/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SNTP client (RFC 4330) over the BSD socket layer
 *
 * One 48-byte SNTPv4 request, one reply: the server's transmit
 * timestamp (bytes 40..43, seconds since 1900) converted to a Unix
 * epoch.  Blocking with a 3 s receive timeout; callers own the
 * retry policy.  A socket-level consumer of the public headers
 * only -- no reach into the stack's packet path.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/socket.h>
#include <eas/net/sntp.h>

#define SNTP_PORT_DEFAULT 123u
#define SNTP_PKT_LEN      48u
#define SNTP_EPOCH_1970   2208988800u /* seconds between 1900 and 1970 */

bool sntp_query(const char *server, uint16_t port, unsigned int *utc_out)
{
	uint32_t ip;
	uint8_t pkt[SNTP_PKT_LEN];
	struct sockaddr_in dst;
	struct timeval tv = {.tv_sec = 3, .tv_usec = 0};
	int s;

	if (server == NULL || utc_out == NULL)
		return false;
	if (!ipv4_parse(server, &ip) || ip == 0)
		return false;
	if (port == 0)
		port = SNTP_PORT_DEFAULT;

	s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0)
		return false;

	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = net_htons(port);
	dst.sin_addr.s_addr = ip;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	memset(pkt, 0, sizeof(pkt));
	pkt[0] = 0x23; /* LI=0, VN=4, Mode=3 (client) */
	/* Nonce in the request's transmit timestamp: RFC 4330 says a
	 * valid server echoes it back as the originate timestamp, so a
	 * forged reply that never saw the request cannot match. */
	uint32_t nonce = eas_tick_get();

	pkt[40] = (uint8_t)(nonce >> 24);
	pkt[41] = (uint8_t)(nonce >> 16);
	pkt[42] = (uint8_t)(nonce >> 8);
	pkt[43] = (uint8_t)nonce;

	if (sendto(s, pkt, sizeof(pkt), (const struct sockaddr *)&dst, sizeof(dst)) !=
	    (int)sizeof(pkt)) {
		closesocket(s);
		return false;
	}

	uint8_t resp[SNTP_PKT_LEN];
	struct sockaddr_in from;
	socklen_t from_len = sizeof(from);
	int n = recvfrom(s, resp, sizeof(resp), (struct sockaddr *)&from, &from_len);

	closesocket(s);
	if (n < (int)sizeof(resp))
		return false;
	/* Only the queried server may answer. */
	if (from.sin_addr.s_addr != ip)
		return false;
	/* LI must not be 3 (alarm: server clock unsynchronized -- RFC
	 * 4330 says such replies MUST be discarded) and the version
	 * must be 3 or 4. */
	if ((resp[0] >> 6) == 3u)
		return false;
	uint8_t version = (resp[0] >> 3) & 0x07u;

	if (version != 3u && version != 4u)
		return false;
	if ((resp[0] & 0x07) != 4u && (resp[0] & 0x07) != 2u)
		return false; /* not a server/broadcast reply */
	if (resp[1] == 0)
		return false; /* stratum 0: kiss-o'-death */
	/* The originate timestamp must echo our nonce. */
	uint32_t orig = ((uint32_t)resp[16] << 24) | ((uint32_t)resp[17] << 16) |
			((uint32_t)resp[18] << 8) | (uint32_t)resp[19];

	if (orig != nonce)
		return false;

	uint32_t secs = ((uint32_t)resp[40] << 24) | ((uint32_t)resp[41] << 16) |
			((uint32_t)resp[42] << 8) | (uint32_t)resp[43];

	if (secs < SNTP_EPOCH_1970)
		return false;
	*utc_out = secs - SNTP_EPOCH_1970;
	return true;
}
