#!/usr/bin/env python3
"""Minimal weather proxy for the lvgl_studio display.

The board does one plain HTTP GET to http://<peer>:8080/ and scans
the response body for the open-meteo field names (weather.c:
temperature_2m, relative_humidity_2m, wind_speed_10m,
weather_code) -- so this proxy fronts current-conditions JSON over
HTTPS (the board stack speaks plain HTTP only) and relays a body
in that shape.  Two upstreams are tried in order: open-meteo.com
(verbatim pass-through), then met.no (its locationforecast is
re-encoded into the same flat fields, symbol_code mapped to a WMO
weather code -- on some hosts Python's TLS handshake to
open-meteo times out while met.no works, and vice versa).

Run this on the host the board is direct-cabled to (it needs
internet access itself, e.g. over Wi-Fi):

    python weather_proxy.py            # listens on TCP 0.0.0.0:8080

Answers are cached for 10 minutes: the board polls every 15 min,
but a cache keeps repeated fetches (reboots, retries) off the
upstream API.  When every upstream is unreachable the proxy
answers 503 immediately (with a 30 s negative cache), so the
board fails fast and flags the snapshot stale on its UI instead
of silently showing old numbers.
"""

import errno
import json
import socket
import sys
import time
import urllib.request

# Shanghai
LAT = 31.2304
LON = 121.4737

# met.no requires an identifying User-Agent (their terms of use).
UA_METNO = "eastra-weather-proxy/1.0 (github.com/wangcd91)"

CACHE_TTL = 600  # seconds

# Negative cache: when every upstream is unreachable, remember the
# failure briefly so the board's fast retries get an instant 503
# instead of each blocking on a 10 s TLS handshake timeout.
REFAIL_TTL = 30  # seconds

# met.no symbol_code -> WMO weather code, matched by longest
# prefix; buckets line up with studio_weather_desc() on the board.
METNO_SYMBOL_WMO = [
    ("clearsky", 0), ("fair", 1), ("partlycloudy", 2), ("cloudy", 3),
    ("fog", 45), ("sleet", 66), ("snow", 71), ("rainshowers", 81),
    ("rain", 61), ("lightrain", 61), ("heavyrain", 65),
    ("drizzle", 51), ("thunder", 95),
]


def metno_symbol_to_wmo(symbol):
    for prefix, code in METNO_SYMBOL_WMO:
        if symbol.startswith(prefix):
            return code
    return 3  # "overcast" and anything unknown -> cloudy/overcast


def get_open_meteo():
    """open-meteo.com current conditions, returned verbatim."""
    url = ("https://api.open-meteo.com/v1/forecast"
           f"?latitude={LAT}&longitude={LON}"
           "&current=temperature_2m,relative_humidity_2m,"
           "wind_speed_10m,weather_code")
    with urllib.request.urlopen(url, timeout=10) as r:
        return r.read()


def get_met_no():
    """met.no locationforecast, re-encoded into the open-meteo shape."""
    url = ("https://api.met.no/weatherapi/locationforecast/2.0/compact"
           f"?lat={LAT}&lon={LON}")
    req = urllib.request.Request(url, headers={"User-Agent": UA_METNO})
    with urllib.request.urlopen(req, timeout=10) as r:
        doc = json.load(r)
    now = doc["properties"]["timeseries"][0]
    d = now["data"]["instant"]["details"]
    sym = ""
    for key in ("next_1_hours", "next_6_hours", "next_12_hours"):
        sym = now["data"].get(key, {}).get("summary", {}).get("symbol_code", "")
        if sym:
            break
    out = {"current": {
        "temperature_2m": round(d["air_temperature"], 1),
        "relative_humidity_2m": round(d.get("relative_humidity", 0)),
        "wind_speed_10m": round(d.get("wind_speed", 0) * 3.6, 1),  # m/s -> km/h
        "weather_code": metno_symbol_to_wmo(sym.split("_")[0]),
    }}
    return json.dumps(out).encode()


UPSTREAMS = [("open-meteo", get_open_meteo), ("met.no", get_met_no)]

cached_body = b""
cached_at = 0.0
failed_at = 0.0


def fetch():
    """Return (body, None) on success, (None, error) on failure."""
    global cached_body, cached_at, failed_at
    now = time.time()
    if cached_body and now - cached_at < CACHE_TTL:
        return cached_body, None
    if now - failed_at < REFAIL_TTL:
        return None, "all upstreams failed recently (negative cache)"
    errors = []
    for name, get in UPSTREAMS:
        try:
            body = get()
            json.loads(body)  # validate; an error page must not reach the board
        except (OSError, ValueError, KeyError) as e:
            errors.append(f"{name}: {e}")
            continue
        cached_body = body
        cached_at = time.time()
        return body, None
    failed_at = now
    return None, "; ".join(errors)


def handle(conn, addr):
    try:
        req = conn.recv(1024)
        if not req.startswith(b"GET"):
            return
        body, err = fetch()
        if err is not None:
            # Answer immediately: the board's HTTP client fails fast
            # (and its UI flags the snapshot stale) instead of
            # waiting out its own timeout on a silent close.
            head = ("HTTP/1.0 503 Service Unavailable\r\n"
                    "Content-Length: 0\r\n"
                    "Connection: close\r\n\r\n").encode()
            conn.sendall(head)
            print(f"weather_proxy: {addr[0]}: upstream failed: {err}",
                  flush=True)
            return
        head = ("HTTP/1.0 200 OK\r\n"
                "Content-Type: application/json\r\n"
                f"Content-Length: {len(body)}\r\n"
                "Connection: close\r\n\r\n").encode()
        conn.sendall(head + body)
        print(f"weather_proxy: answered {addr[0]}", flush=True)
    except OSError as e:
        print(f"weather_proxy: {addr[0]}: {e}", flush=True)
    finally:
        conn.close()


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("0.0.0.0", 8080))
    except OSError as e:
        if e.errno == errno.EADDRINUSE:
            print("weather_proxy: tcp/8080 already in use -- another "
                  "instance (or a local dev server) is probably still "
                  "running; stop it first and retry", flush=True)
        else:
            print(f"weather_proxy: bind tcp/8080 failed: {e}", flush=True)
        sys.exit(1)
    srv.listen(2)
    print("weather_proxy: listening on tcp/8080 -- Ctrl+C to stop",
          flush=True)
    # Pre-warm the cache so the board's single-shot GET is fast.
    _, err = fetch()
    if err is not None:
        print(f"weather_proxy: upstream pre-warm failed: {err}", flush=True)
    while True:
        conn, addr = srv.accept()
        handle(conn, addr)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
