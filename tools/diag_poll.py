#!/usr/bin/env python3
"""Long-run /api/diag polling script for UsbAmpControl (Python stdlib only).

Usage:
    python3 tools/diag_poll.py http://amp.local --interval 600 --out diag.jsonl
"""

import argparse
import datetime
import http.client
import json
import math
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from typing import Any, Dict, Optional


MAX_DIAG_RESPONSE_BYTES = 65536


def _is_finite_number(value: Any) -> bool:
    return (
        isinstance(value, (int, float))
        and not isinstance(value, bool)
        and math.isfinite(value)
    )


class _NoRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Reject all HTTP 3xx redirects so polls cannot escape scheme or host."""

    def _reject(self, req: urllib.request.Request, fp: Any, code: int, msg: str, headers: Any) -> None:
        if fp is not None:
            try:
                fp.close()
            except Exception:
                pass
        raise urllib.error.HTTPError(
            req.full_url,
            code,
            f"HTTP redirect blocked ({code} {msg})",
            headers,
            None,
        )

    def redirect_request(self, req, fp, code, msg, headers, newurl):  # type: ignore[override]
        self._reject(req, fp, code, msg, headers)

    def http_error_302(self, req, fp, code, msg, headers):  # type: ignore[override]
        self._reject(req, fp, code, msg, headers)

    http_error_301 = http_error_303 = http_error_307 = http_error_308 = http_error_302


def build_diag_url(base_url: str) -> str:
    raw = base_url.strip()
    if "://" not in raw:
        raw = "http://" + raw
    parsed = urllib.parse.urlparse(raw)
    if parsed.scheme not in ("http", "https"):
        raise ValueError(
            f"Unsupported URL scheme {parsed.scheme!r}; expected 'http' or 'https'"
        )
    if not parsed.netloc or not parsed.hostname:
        raise ValueError(f"Missing host in URL {base_url!r}")
    port = parsed.port  # Validates numeric port range (0..65535) if present
    if port is not None and port < 1:
        raise ValueError(f"Invalid port {port} in URL {base_url!r}")
    path = parsed.path.rstrip("/")
    if not path.endswith("/api/diag"):
        path = (path + "/api/diag") if path else "/api/diag"
    return urllib.parse.urlunparse(parsed._replace(path=path))


def utc_now_iso() -> str:
    return (
        datetime.datetime.now(datetime.timezone.utc)
        .replace(microsecond=0)
        .isoformat()
        .replace("+00:00", "Z")
    )


def fetch_diag(url: str, timeout_s: float) -> Dict[str, Any]:
    req = urllib.request.Request(
        url,
        headers={"Accept": "application/json", "Cache-Control": "no-cache"},
        method="GET",
    )
    opener = urllib.request.build_opener(_NoRedirectHandler)
    with opener.open(req, timeout=timeout_s) as resp:
        raw_bytes = resp.read(MAX_DIAG_RESPONSE_BYTES + 1)
    if len(raw_bytes) > MAX_DIAG_RESPONSE_BYTES:
        raise ValueError(
            f"/api/diag response exceeded {MAX_DIAG_RESPONSE_BYTES} bytes"
        )
    body = raw_bytes.decode("utf-8", errors="replace")
    data = json.loads(body)
    if not isinstance(data, dict):
        raise ValueError("Expected JSON object from /api/diag")
    return data


class PollTracker:
    """Tracks state across polls and emits one-line anomaly notifications."""

    def __init__(self, stack_threshold: int = 512) -> None:
        self.stack_threshold = stack_threshold
        self.reachable: Optional[bool] = None
        self.last_boots: Optional[int] = None
        self.min_heap_seen: Optional[int] = None
        self.low_stack_reported: Dict[str, int] = {}
        self.prev_crash_lockout: bool = False

    def handle_error(self, ts: str, err_msg: str) -> None:
        if self.reachable is not False:
            print(f"[{ts}] UNREACHABLE: {err_msg}", flush=True)
            self.reachable = False

    def handle_sample(self, ts: str, data: Dict[str, Any]) -> bool:
        """Process one /api/diag payload. Returns True if reset.boots increased."""
        reset_increased = False

        if self.reachable is False:
            print(f"[{ts}] REACHABLE again", flush=True)
        self.reachable = True

        reset = data.get("reset")
        if isinstance(reset, dict):
            boots = reset.get("boots")
            reason = reset.get("reason", "unknown")
            if _is_finite_number(boots):
                boots_int = int(boots)
                if self.last_boots is not None and boots_int > self.last_boots:
                    print(
                        f"[{ts}] RESET DETECTED: boots {self.last_boots} -> {boots_int} "
                        f"(reason={reason})",
                        flush=True,
                    )
                    reset_increased = True
                self.last_boots = boots_int

        heap = data.get("heap")
        if isinstance(heap, dict):
            min_free = heap.get("min_free")
            if _is_finite_number(min_free):
                min_free_int = int(min_free)
                if self.min_heap_seen is None:
                    self.min_heap_seen = min_free_int
                elif min_free_int < self.min_heap_seen:
                    print(
                        f"[{ts}] HEAP NEW LOW: min_free {self.min_heap_seen} -> "
                        f"{min_free_int} bytes",
                        flush=True,
                    )
                    self.min_heap_seen = min_free_int

        stacks = data.get("stack_min_free")
        if isinstance(stacks, dict):
            for task_name, margin in stacks.items():
                if not _is_finite_number(margin):
                    continue
                margin_int = int(margin)
                if margin_int < self.stack_threshold:
                    prev_low = self.low_stack_reported.get(task_name)
                    if prev_low is None or margin_int < prev_low:
                        print(
                            f"[{ts}] LOW STACK: task '{task_name}' min_free="
                            f"{margin_int} bytes (< {self.stack_threshold})",
                            flush=True,
                        )
                        self.low_stack_reported[task_name] = margin_int

        power = data.get("power")
        if isinstance(power, dict):
            crash_lockout = bool(power.get("crash_lockout", False))
            if crash_lockout and not self.prev_crash_lockout:
                streak = power.get("crash_streak")
                print(
                    f"[{ts}] CRASH LOCKOUT ACTIVE (crash_streak={streak})",
                    flush=True,
                )
            self.prev_crash_lockout = crash_lockout

        return reset_increased


def main(argv: Optional[list] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Poll UsbAmpControl /api/diag and record JSONL telemetry."
    )
    parser.add_argument(
        "url",
        help="Device base URL or full /api/diag URL (e.g. http://amp.local)",
    )
    parser.add_argument(
        "--interval",
        type=float,
        default=600.0,
        help="Seconds between polls (default: 600)",
    )
    parser.add_argument(
        "--out",
        default="diag.jsonl",
        help="Output JSONL file to append to (default: diag.jsonl)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=5.0,
        help="HTTP request timeout in seconds (default: 5.0)",
    )
    parser.add_argument(
        "--count",
        type=int,
        default=0,
        help="Stop after N polls (0 = run forever, default: 0)",
    )
    parser.add_argument(
        "--fail-on-reset",
        action="store_true",
        help="Exit non-zero immediately if reset.boots increases",
    )
    args = parser.parse_args(argv)

    try:
        target_url = build_diag_url(args.url)
    except ValueError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 2
    tracker = PollTracker(stack_threshold=512)
    polls_done = 0

    try:
        while True:
            ts = utc_now_iso()
            record: Dict[str, Any] = {"ts": ts, "url": target_url}
            reset_increased = False

            try:
                data = fetch_diag(target_url, args.timeout)
                record["ok"] = True
                record["diag"] = data
                reset_increased = tracker.handle_sample(ts, data)
            except (
                urllib.error.URLError,
                http.client.HTTPException,
                TimeoutError,
                OSError,
                ValueError,
                json.JSONDecodeError,
            ) as exc:
                err_msg = str(exc)
                record["ok"] = False
                record["error"] = err_msg
                tracker.handle_error(ts, err_msg)

            with open(args.out, "a", encoding="utf-8") as fh:
                fh.write(json.dumps(record, separators=(",", ":")) + "\n")

            if reset_increased and args.fail_on_reset:
                return 2

            polls_done += 1
            if args.count > 0 and polls_done >= args.count:
                return 0

            time.sleep(max(0.0, args.interval))
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
