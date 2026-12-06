/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief HTTP client (HTTP/1.0, GET) over the BSD socket layer
 *
 * Deliberately minimal: HTTP/1.0 with Connection: close bounds the
 * exchange -- the server must send Content-Length (no chunked in
 * 1.0) and close the TCP connection when done, which terminates
 * the receive loop naturally.  One request buffer (static), the
 * response goes into the caller's buffer; headers are parsed in
 * place and the body pointer set past them.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/config.h>
#include <eas/net/dns.h>
#include <eas/net/http.h>
#include <eas/net/net.h>
#include <eas/net/socket.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/compiler.h>

/* One static request buffer: the GET line is small and this keeps
 * it off thread stacks (the shell thread's is tight). */
static char http_req[192];

/* Simple port parser (no libc dependency). */
static int parse_port(const char *s)
{
	int v = 0;

	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s++ - '0');
		if (v > 65535)
			return 80;
	}
	return v;
}

/* "http://" + host[:port] + path -> host, port, path.  Returns 0
 * on success; the pointers reference @p url (no copy, no alloc). */
static int url_parse(const char *url, const char **host, size_t *host_len, uint16_t *port,
		     const char **path)
{
	const char *p = url;

	if (strncmp(p, "http://", 7) != 0)
		return -1;
	p += 7;

	const char *colon = strchr(p, ':');
	const char *slash = strchr(p, '/');

	if (slash != NULL && colon != NULL && colon < slash) {
		*host_len = (size_t)(colon - p);
		*port = (uint16_t)parse_port(colon + 1);
	} else if (slash != NULL) {
		*host_len = (size_t)(slash - p);
		*port = 80;
	} else {
		*host_len = strlen(p);
		*port = 80;
	}
	if (*host_len == 0 || *host_len > 60)
		return -1;

	*host = p;
	*path = slash ? slash : "/";
	return 0;
}

/* Find the \r\n\r\n header/body separator (no strstr in the libc). */
static char *find_header_end(char *buf, size_t len)
{
	for (size_t i = 0; i + 4u <= len; i++) {
		if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' &&
		    buf[i + 3] == '\n')
			return buf + i;
	}
	return NULL;
}

int eas_http_get(const char *url, char *body, size_t body_cap, struct eas_http_response *resp)
{
	const char *host;
	size_t host_len;
	uint16_t port;
	const char *path;

	if (url == NULL || body == NULL || body_cap < 256)
		return -1;
	if (url_parse(url, &host, &host_len, &port, &path) != 0)
		return -1;

	char hostname[64];

	if (host_len >= sizeof(hostname))
		return -1;
	memcpy(hostname, host, host_len);
	hostname[host_len] = '\0';

	uint32_t ip;

	if (eas_dns_resolve(hostname, &ip) != 0)
		return -1;

	int s = socket(AF_INET, SOCK_STREAM, 0);

	if (s < 0)
		return -1;

	struct sockaddr_in dst;

	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = net_htons(port);
	dst.sin_addr.s_addr = ip;

	/* Timeouts before connect(): the handshake itself must be
	 * bounded too -- a black-holed address would otherwise block
	 * for the whole SYN-retransmit schedule.  SO_SNDTIMEO keeps
	 * the request send from hanging likewise. */
	struct timeval tv = {.tv_sec = CONFIG_HTTP_TIMEOUT_MS / 1000u,
			     .tv_usec = (CONFIG_HTTP_TIMEOUT_MS % 1000u) * 1000u};

	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	if (connect(s, (const struct sockaddr *)&dst, sizeof(dst)) != 0) {
		closesocket(s);
		return -1;
	}

	/* Build and send: "GET path HTTP/1.0\r\nHost: host\r\n..." */
	int pos = 0;

#define APPEND(str)                                       \
	do {                                              \
		size_t _l = strlen(str);                  \
		if ((size_t)pos + _l >= sizeof(http_req)) \
			goto too_long;                    \
		memcpy(http_req + pos, str, _l);          \
		pos += (int)_l;                           \
	} while (0)

	APPEND("GET ");
	APPEND(path);
	APPEND(" HTTP/1.0\r\nHost: ");
	APPEND(hostname);
	APPEND("\r\nUser-Agent: eastra/1.0\r\nConnection: close\r\n\r\n");

	if (send(s, http_req, (size_t)pos) != pos) {
		closesocket(s);
		return -1;
	}

	/* Receive the entire response into the caller's buffer. */
	size_t total = 0;
	bool timed_out = false;

	while (total < body_cap - 1u) {
		int n = recv(s, body + total, body_cap - 1u - total);

		if (n == 0)
			break; /* peer closed: normal end of stream */
		if (n < 0) {
			timed_out = true; /* error or SO_RCVTIMEO expiry */
			break;
		}
		total += (size_t)n;
	}
	closesocket(s);
	body[total] = '\0';

	if (total < 16)
		return -1;
	/* A timeout cut the stream short: the partial body would pose
	 * as a complete response -- fail the whole exchange instead. */
	if (timed_out)
		return -1;

	/* Parse the status line: "HTTP/1.x NNN ..." -- the status
	 * code starts at offset 9 (7 for "HTTP/1.", 1 version digit,
	 * 1 space). */
	if (strncmp(body, "HTTP/1.", 7) != 0)
		return -1;
	uint16_t status = 0;

	for (int i = 0; i < 3 && body[9 + i] >= '0' && body[9 + i] <= '9'; i++)
		status = (uint16_t)(status * 10u + (uint16_t)(body[9 + i] - '0'));
	if (status < 100 || status > 599)
		return -1;

	char *sep = find_header_end(body, total);

	if (sep == NULL)
		return -1;
	size_t header_len = (size_t)(sep - body) + 4u;

	if (resp != NULL) {
		resp->status = status;
		resp->body = body + header_len;
		resp->body_len = total - header_len;
	}
	return 0;

too_long:
	closesocket(s);
	return -1;
}

/* ---- "httpget" shell command ---------------------------------------- */

static void http_get_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc != 2) {
		printk("usage: httpget <url>\n");
		return;
	}

	/* Response buffer for the httpget shell command, placed in the
	 * 1 MiB external FSMC SRAM (NOLOAD, costs zero internal RAM).
	 * Large enough for real web pages, not just tiny API stubs. */
	static char http_buf[CONFIG_HTTP_BUF_SIZE] EAS_EXT_RAM;
	struct eas_http_response r;

	printk("httpget: %s ...\n", argv[1]);
	if (eas_http_get(argv[1], http_buf, sizeof(http_buf), &r) != 0) {
		printk("httpget: failed (DNS/connect/timeout)\n");
		return;
	}
	printk("httpget: %u, %u bytes body\n", r.status, (unsigned)r.body_len);

	/* Print the first few lines of the body (printk has no %.*s:
	 * copy each line to a small stack buffer). */
	size_t lines = 0;
	size_t consumed = 0;
	char line[80];

	for (const char *p = r.body; p < r.body + r.body_len && lines < 8;) {
		const char *nl = memchr(p, '\n', (size_t)(r.body + r.body_len - p));

		if (nl == NULL)
			nl = r.body + r.body_len;
		size_t len = (size_t)(nl - p);

		if (len > sizeof(line) - 1u)
			len = sizeof(line) - 1u;
		memcpy(line, p, len);
		line[len] = '\0';
		printk("%s\n", line);
		consumed = (size_t)(nl - r.body) + 1u;
		p = nl + 1;
		lines++;
	}
	if (consumed < r.body_len)
		printk("... (%u more bytes)\n", (unsigned)(r.body_len - consumed));
}

EAS_SHELL_CMD_ADD(httpget, http_get_cmd, "fetch a URL over HTTP (GET, HTTP/1.0)");
