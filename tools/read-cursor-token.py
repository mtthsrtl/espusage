#!/usr/bin/env python3
"""Decrypt Cursor's cursor-safe-storage accessToken and print session cookie value."""
from __future__ import annotations

import base64
import json
import os
import re
import sqlite3
import sys


def fail(msg: str, code: int = 1) -> None:
    print(msg, file=sys.stderr)
    raise SystemExit(code)


def load_aes_key() -> bytes:
    local_state = os.path.join(os.environ["APPDATA"], "Cursor", "Local State")
    if not os.path.isfile(local_state):
        fail(f"Cursor Local State missing: {local_state}")
    with open(local_state, encoding="utf-8") as fh:
        state = json.load(fh)
    enc_key_b64 = state.get("os_crypt", {}).get("encrypted_key")
    if not enc_key_b64:
        fail("os_crypt.encrypted_key missing in Cursor Local State")
    enc_key = base64.b64decode(enc_key_b64)
    if not enc_key.startswith(b"DPAPI"):
        fail("unexpected encrypted_key prefix (expected DPAPI)")
    try:
        import win32crypt
    except ImportError:
        fail("pywin32 required: python -m pip install pywin32")
    return win32crypt.CryptUnprotectData(enc_key[5:], None, None, None, 0)[1]


def decrypt_safe_storage(value: str, key: bytes) -> str:
    if not value.startswith("cursor-safe-storage:v1:"):
        return value
    try:
        from Crypto.Cipher import AES
    except ImportError:
        fail("pycryptodome required: python -m pip install pycryptodome==3.21.0")
    blob = base64.b64decode(value.split(":", 2)[2])
    if not blob.startswith(b"v10"):
        fail("unexpected safe-storage blob prefix")
    nonce, cipher, tag = blob[3:15], blob[15:-16], blob[-16:]
    plain = AES.new(key, AES.MODE_GCM, nonce=nonce).decrypt_and_verify(cipher, tag)
    return plain.decode("utf-8")


def jwt_subject(token: str) -> str:
    parts = token.split(".")
    if len(parts) < 2:
        return ""
    padded = parts[1] + "=" * ((4 - len(parts[1]) % 4) % 4)
    try:
        claims = json.loads(base64.urlsafe_b64decode(padded.encode("ascii")))
    except Exception:
        return ""
    return str(claims.get("sub") or "")


def main() -> None:
    db_path = os.path.join(os.environ["APPDATA"], "Cursor", "User", "globalStorage", "state.vscdb")
    if not os.path.isfile(db_path):
        fail(f"Cursor DB missing: {db_path}")
    db = sqlite3.connect(db_path)
    row = db.execute("SELECT value FROM ItemTable WHERE key='cursorAuth/accessToken'").fetchone()
    if not row or not row[0]:
        fail("cursorAuth/accessToken not found")
    raw = str(row[0])
    if raw.startswith("cursor-safe-storage:"):
        token = decrypt_safe_storage(raw, load_aes_key())
    else:
        token = raw.strip()
    if not token:
        fail("empty Cursor access token after decrypt")
    # ESP firmware accepts JWT and builds WorkosCursorSessionToken=sub::jwt
    # Prefer explicit session form for older firmware compatibility.
    subject = jwt_subject(token)
    session = f"{subject}::{token}" if subject and "::" not in token else token
    print(session)


if __name__ == "__main__":
    main()
