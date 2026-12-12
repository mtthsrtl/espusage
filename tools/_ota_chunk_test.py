#!/usr/bin/env python3
"""TCP OTA smoke test: HTTP begin/finish + raw stream on :8032."""
import json
import pathlib
import socket
import sys
import time
import urllib.error
import urllib.request
from urllib.parse import urlparse

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://192.168.178.123"
FW = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else pathlib.Path(
    r"E:\espusage\.pio\build\guition-4848s040\firmware.bin"
)
CHUNK = 16 * 1024


def call(path, data=None, headers=None, timeout=60):
    req = urllib.request.Request(
        BASE + path,
        data=data if data is not None else b"",
        method="POST",
        headers=headers or {},
    )
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.status, r.read()


def main():
    host = urlparse(BASE).hostname
    fw = FW.read_bytes()
    print(f"target={BASE} bytes={len(fw)}")
    try:
        call("/api/ota/abort", timeout=10)
    except Exception as exc:
        print("abort ignore", exc)
    time.sleep(0.4)
    status, body = call(f"/api/ota/begin?size={len(fw)}", timeout=45)
    print("begin", status, body[:120])
    if status != 200:
        return 1
    # Panel defers Update.begin() to the next loop tick after the HTTP response.
    time.sleep(1.5)
    t0 = time.time()
    with socket.create_connection((host, 8032), timeout=30) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sent = 0
        while sent < len(fw):
            n = sock.send(fw[sent : sent + CHUNK])
            if n <= 0:
                raise RuntimeError("tcp send stalled")
            sent += n
            if sent == len(fw) or sent % (128 * 1024) < CHUNK:
                print(f"tcp {sent}/{len(fw)} {time.time() - t0:.1f}s")
            # give the panel loop time to drain + flash
            if sent % (64 * 1024) < CHUNK:
                time.sleep(0.01)
    print(f"tcp done {time.time() - t0:.1f}s")
    time.sleep(0.5)
    try:
        status, body = call("/api/ota/finish", timeout=90)
        print("finish", status, body[:120])
    except urllib.error.HTTPError as exc:
        print("finish HTTP", exc.code, exc.read()[:200])
        return 1
    except Exception as exc:
        # reboot may drop the socket after OK
        print("finish err", exc)
    time.sleep(16)
    with urllib.request.urlopen(BASE + "/api/diagnostics", timeout=20) as r:
        d = json.load(r)
    print(
        "after",
        d.get("version"),
        "up",
        round(d.get("uptime_ms", 0) / 1000),
        "reset",
        d.get("reset_reason"),
    )
    return 0 if str(d.get("version", "")).startswith("0.12.16") else 1


if __name__ == "__main__":
    raise SystemExit(main())
