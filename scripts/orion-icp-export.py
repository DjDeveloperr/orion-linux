#!/usr/bin/env python3
"""Optional read-only bridge exporting iCloud Keychain credentials from icp vault as JSON for Orion.

Install as ~/.config/icp/orion-export (chmod 700), or point ORION_ICP_HELPER at this script
with ORION_ICP_PYTHON set to the icp virtualenv python3 binary.
"""

from __future__ import annotations

import json
import re
import sys
from urllib.parse import parse_qs, urlparse

from icp.vault.store import load_vault

_BASE32_RE = re.compile(r"^[A-Z2-7]+=*$")


def _normalize_url(domain: str) -> str:
    d = (domain or "").strip()
    if not d:
        return ""
    if "://" not in d:
        d = "https://" + d
    return d.rstrip("/")


def _extract_totp_secret(totp: str) -> str:
    raw = (totp or "").strip()
    if not raw:
        return ""
    secret = raw
    if raw.lower().startswith("otpauth://"):
        parsed = urlparse(raw)
        qs = parse_qs(parsed.query)
        vals = qs.get("secret") or qs.get("SECRET") or []
        secret = vals[0] if vals else ""
    secret = re.sub(r"\s+", "", secret).upper()
    if not secret or not _BASE32_RE.match(secret):
        return ""
    return secret


def main() -> int:
    store = load_vault()
    out = []
    for cred in store.all():
        url = _normalize_url(cred.domain)
        if not url:
            continue
        out.append(
            {
                "url": url,
                "username": cred.username or "",
                "password": cred.password or "",
                "verification_key": _extract_totp_secret(cred.totp),
            }
        )
    sys.stdout.write(json.dumps(out, separators=(",", ":")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
