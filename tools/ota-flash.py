#!/usr/bin/env python3
"""Reliable ESPUsage OTA flasher (HTTP arm + TCP :8032 + status poll).

Waits until Update.begin finished and TCP is listening before sending bytes,
paces the stream, then relies on firmware auto-finalize (or POSTs /finish).
"""
from __future__ import annotations

import argparse
import json
import pathlib
import socket
import sys
import time
import urllib.error
import urllib.request
from urllib.parse import urlparse

DEFAULT_FW = pathlib.Path(r"E:\espusage\.pio\build\guition-4848s040\firmware.bin")
CHUNK = 4 * 1024
PACE_EVERY = 16 * 1024
PACE_SLEEP = 0.025
DRAIN_SLEEP = 4.0


def http(method: str, url: str, data: bytes | None = None, timeout: float = 30):
    req = urllib.request.Request(url, data=data if data is not None else (b"" if method != "GET" else None), method=method)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        body = r.read()
        return r.status, body


def get_json(url: str, timeout: float = 15) -> dict:
    status, body = http("GET", url, timeout=timeout)
    if status != 200:
        raise RuntimeError(f"GET {url} -> {status}")
    return json.loads(body.decode("utf-8", "replace"))


def post(url: str, timeout: float = 45):
    return http("POST", url, data=b"", timeout=timeout)


def wait_ready(base: str, timeout_s: float = 20.0) -> dict:
    """Poll /api/ota/status until begin finished and TCP listen is up.

    Older firmware without /api/ota/status falls back to a fixed settle delay.
    """
    deadline = time.time() + timeout_s
    last: dict = {}
    status_supported = True
    while time.time() < deadline:
        try:
            last = get_json(base + "/api/ota/status", timeout=5)
            active = bool(last.get("active"))
            pending = bool(last.get("pending"))
            listening = bool(last.get("listening"))
            if active and not pending and listening:
                return last
            if last.get("error"):
                raise RuntimeError(f"OTA error while waiting: {last}")
        except urllib.error.HTTPError as exc:
            if exc.code == 404:
                status_supported = False
                break
        except urllib.error.URLError:
            pass
        except json.JSONDecodeError:
            status_supported = False
            break
        time.sleep(0.2)
    if not status_supported:
        # Update.begin() erases flash; give legacy firmware time before TCP blast.
        print("note: /api/ota/status missing — settle 5.0s (legacy firmware)")
        time.sleep(5.0)
        return {"legacy": True}
    raise TimeoutError(f"OTA not ready after {timeout_s}s last={last}")


def wait_reboot(base: str, expect_version: str | None, timeout_s: float = 90.0) -> dict:
    deadline = time.time() + timeout_s
    time.sleep(3.0)
    last_err = None
    while time.time() < deadline:
        try:
            d = get_json(base + "/api/diagnostics", timeout=8)
            ver = str(d.get("version", ""))
            up = int(d.get("uptime_ms") or 0)
            if up < 120000 and (not expect_version or ver == expect_version or ver.endswith(expect_version)):
                return d
            if up < 60000:
                return d
        except Exception as exc:  # noqa: BLE001
            last_err = exc
        time.sleep(1.5)
    raise TimeoutError(f"device did not come back: {last_err}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Reliable OTA flash for ESPUsage panel")
    ap.add_argument("host", nargs="?", default="192.168.178.123", help="Panel IP or http URL")
    ap.add_argument("firmware", nargs="?", type=pathlib.Path, default=DEFAULT_FW)
    ap.add_argument("--expect-version", default=None, help="Optional version string to verify after reboot")
    args = ap.parse_args()

    base = args.host if args.host.startswith("http") else f"http://{args.host}"
    host = urlparse(base).hostname
    fw_path: pathlib.Path = args.firmware
    if not fw_path.is_file():
        print(f"missing firmware: {fw_path}", file=sys.stderr)
        return 2
    fw = fw_path.read_bytes()
    print(f"target={base} file={fw_path} bytes={len(fw)}")

    try:
        post(base + "/api/ota/abort", timeout=8)
        print("aborted previous session")
    except Exception as exc:  # noqa: BLE001
        print(f"abort ignore: {exc}")
    time.sleep(0.5)

    status, body = post(base + f"/api/ota/begin?size={len(fw)}", timeout=45)
    print("begin", status, body[:160])
    if status != 200:
        return 1

    st = wait_ready(base, timeout_s=25.0)
    print("ready", st)

    t0 = time.time()
    sent = 0
    with socket.create_connection((host, 8032), timeout=20) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sock.settimeout(60)
        while sent < len(fw):
            piece = fw[sent : sent + CHUNK]
            try:
                n = sock.send(piece)
            except (BrokenPipeError, ConnectionResetError, OSError) as exc:
                # Auto-finalize may close the socket once expected size is reached.
                if sent >= len(fw) * 0.98:
                    print(f"tcp closed near end after {sent} bytes ({exc})")
                    break
                raise
            if n <= 0:
                raise RuntimeError("tcp send stalled")
            sent += n
            if sent == len(fw) or sent % (128 * 1024) < CHUNK:
                elapsed = time.time() - t0
                rate = sent / elapsed / 1024 if elapsed > 0 else 0
                print(f"tcp {sent}/{len(fw)} {elapsed:.1f}s {rate:.0f} KiB/s")
            if sent % PACE_EVERY < CHUNK:
                time.sleep(PACE_SLEEP)
        # Keep the socket open so the panel can drain LwIP → Update before we
        # POST /finish (legacy firmware has no auto-finalize).
        print(f"tcp sent={sent}; draining {DRAIN_SLEEP:.1f}s before close/finish")
        time.sleep(DRAIN_SLEEP)
        try:
            sock.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        time.sleep(0.5)

    print(f"tcp stream done sent={sent} in {time.time() - t0:.1f}s")

    # Prefer firmware auto-finalize when status API exists; always try /finish
    # on legacy firmware (404 status must NOT skip finish).
    finished = False
    legacy = False
    try:
        st = get_json(base + "/api/ota/status", timeout=5)
        print("status after tcp", st)
        if not st.get("active"):
            finished = True
        elif st.get("expected") and int(st.get("bytes") or 0) < int(st["expected"]):
            # Give the aggressive pump a bit more time on new firmware.
            time.sleep(2.0)
            st = get_json(base + "/api/ota/status", timeout=5)
            print("status retry", st)
            if not st.get("active"):
                finished = True
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            legacy = True
            print("status API absent — will POST /finish")
        else:
            print(f"status HTTP {exc.code} — will POST /finish")
    except Exception as exc:  # noqa: BLE001
        # Connection drop usually means auto-reboot already started.
        print(f"status after tcp: {exc} (probe finish/reboot)")
        finished = True

    if not finished:
        time.sleep(0.3)
        try:
            status, body = post(base + "/api/ota/finish", timeout=90)
            print("finish", status, body[:120])
            finished = status == 200
        except urllib.error.HTTPError as exc:
            err_body = exc.read()[:200]
            print(f"finish HTTP {exc.code}: {err_body}", file=sys.stderr)
            if exc.code >= 500:
                return 1
            # 4xx after auto-reboot race is possible; still wait for device.
            finished = True
        except Exception as exc:  # noqa: BLE001
            print(f"finish err (often OK if already rebooting): {exc}")
            finished = True
        if legacy and not finished:
            print("legacy finish failed", file=sys.stderr)
            return 1

    diag = wait_reboot(base, args.expect_version, timeout_s=90.0)
    print(
        "after",
        diag.get("version"),
        "up",
        round(int(diag.get("uptime_ms") or 0) / 1000),
        "reset",
        diag.get("reset_reason"),
    )
    if args.expect_version and str(diag.get("version", "")) != args.expect_version:
        print(f"version mismatch want={args.expect_version} got={diag.get('version')}", file=sys.stderr)
        return 1
    print("OTA OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
