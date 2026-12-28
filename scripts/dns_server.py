#!/usr/bin/env python3
"""Minimal transparent DNS proxy for the direct-cable board link.

The Windows PC peer has no usable DNS service: the ICS
SharedAccess service binds udp/53 even unconfigured (and ignores
queries from outside its own subnet), and it cannot be stopped
without a reboot.  The proxy therefore serves the port the board
is configured with (default 15353; pair with
CONFIG_DNS_PORT), relaying queries verbatim to an upstream
resolver (the Wi-Fi gateway, fallback 223.5.5.5) and the answer
back -- replies come from the queried address, as the client's
strict source check requires.

    python dns_server.py            # listens on udp/15353
    python dns_server.py 53         # the standard port, when free
"""

import errno
import socket
import sys

UPSTREAM = ["192.168.1.1", "223.5.5.5"]


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 15353
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.bind(("0.0.0.0", port))
    except OSError as e:
        if e.errno == errno.EADDRINUSE:
            print(f"dns_server: udp/{port} already in use -- another "
                  f"instance, or (for 53) the Windows ICS service; "
                  f"pick a different port or stop the holder", flush=True)
        else:
            print(f"dns_server: bind udp/{port} failed: {e}", flush=True)
        sys.exit(1)
    print(f"dns_server: listening on udp/{port}, upstream {UPSTREAM[0]} "
          f"-- Ctrl+C to stop", flush=True)

    while True:
        data, addr = s.recvfrom(1024)
        if len(data) < 12:
            continue
        reply = None
        for up in UPSTREAM:
            u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            u.settimeout(3)
            try:
                u.sendto(data, (up, 53))
                reply, _ = u.recvfrom(2048)
            except OSError:
                continue
            finally:
                u.close()
            if reply:
                break
        if not reply:
            # SERVFAIL: flags bit 0x2 set, answers zeroed
            hdr = bytearray(data[:12])
            hdr[2] = (hdr[2] & 0xF0) | 0x80 | 0x02
            for i in range(6, 12):
                hdr[i] = 0
            reply = bytes(hdr) + data[12:]
        s.sendto(reply, addr)
        print(f"dns_server: answered {addr[0]} ({len(reply)} bytes)",
              flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
