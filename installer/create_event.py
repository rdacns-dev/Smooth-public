import hashlib
import hmac
import json
import os
import secrets
import sys
import time
import urllib.request
from datetime import datetime, timedelta
from pathlib import Path
from urllib.parse import urlsplit


class GoogleRedirects(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        target = urlsplit(newurl)
        if target.scheme != "https" or target.hostname != "script.googleusercontent.com" or target.port not in (None, 443):
            raise ValueError("Unexpected redirect")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def create():
    try:
        sys.path.insert(0, os.environ["SMOOTH_CALENDAR_PROJECT"])
        from calendar_bot.vault import unpack

        blob = Path(os.environ["SMOOTH_CALENDAR_VAULT"]).read_bytes()
        settings = dict(
            line.split("=", 1)
            for line in unpack(blob).decode("utf-8-sig").splitlines()
            if "=" in line and not line.startswith("#")
        )
        url = settings["BRIDGE_URL"].strip()
        key = settings["BRIDGE_SECRET"]
        target = urlsplit(url)
        if (target.scheme != "https" or target.hostname != "script.google.com"
                or target.port not in (None, 443) or target.username is not None
                or not target.path.endswith("/exec") or len(key) < 32):
            return "CONFIG"
    except Exception:
        return "CONFIG"

    try:
        event = json.load(sys.stdin.buffer)
        title = event["title"].strip()
        if not title or len(title.encode("utf-16-le")) // 2 > 200:
            return "INVALID"
        start = datetime(1970, 1, 1) + timedelta(seconds=event["start"])
        all_day = event.get("allDay", False)
        end_seconds = event.get("end", event["start"] + (86400 if all_day else 1800))
        end = datetime(1970, 1, 1) + timedelta(seconds=end_seconds)
        if not 0 < (end - start).total_seconds() <= 86400:
            return "INVALID"
        stamp = time.time_ns() // 1_000_000
        payload = {
            "action": "create",
            "timestamp": stamp,
            "signature": hmac.new(key.encode(), f"create:{stamp}".encode(), hashlib.sha256).hexdigest(),
            "nonce": secrets.token_hex(16),
            "title": title,
            "start": round(start.timestamp() * 1000),
            "end": round(end.timestamp() * 1000),
            "allDay": all_day,
        }
    except (ValueError, KeyError, TypeError, OverflowError, OSError):
        return "INVALID"

    try:
        request = urllib.request.Request(
            url, data=json.dumps(payload).encode(),
            headers={"Content-Type": "application/json"}, method="POST",
        )
        with urllib.request.build_opener(GoogleRedirects()).open(request, timeout=15) as response:
            result = json.loads(response.read(65536))
        if result.get("ok") is True:
            return "OK"
        if result.get("code") in ("CONFLICT", "INVALID_REQUEST"):
            return "CONFLICT" if result["code"] == "CONFLICT" else "INVALID"
        return "REJECTED"
    except Exception:
        return "UNKNOWN"


if __name__ == "__main__":
    print(create())
