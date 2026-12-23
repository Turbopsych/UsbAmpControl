#!/usr/bin/env python3
"""Unit tests for tools/gzip_asset.py, tools/diag_poll.py, and tools/analyze_hypex_pcap.py."""

from __future__ import annotations

import gzip
import http.server
import io
import json
import os
import pathlib
import struct
import sys
import tempfile
import threading
import unittest
import urllib.error
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import analyze_hypex_pcap as pcap_tool  # noqa: E402
import diag_poll  # noqa: E402
import gzip_asset  # noqa: E402


def _make_usbpcap_interrupt_record(
    bus: int,
    dev_addr: int,
    ep_addr: int,
    is_from_device: bool,
    payload: bytes,
) -> bytes:
    header_len = 27
    irp_id = 1
    usbd_status = 0
    urb_func = 0
    info = 0x01 if is_from_device else 0x00
    xfer_type = pcap_tool.USBPCAP_TRANSFER_INTERRUPT
    hdr = struct.pack(
        "<HQIHBHHBBI",
        header_len,
        irp_id,
        usbd_status,
        urb_func,
        info,
        bus,
        dev_addr,
        ep_addr,
        xfer_type,
        len(payload),
    )
    return hdr + payload


def _make_pcap_bytes(raw_records: list[bytes], linktype: int = pcap_tool.LINKTYPE_USBPCAP) -> bytes:
    global_hdr = struct.pack(
        "<IHHiIII",
        0xA1B2C3D4,
        2,
        4,
        0,
        0,
        65535,
        linktype,
    )
    chunks = [global_hdr]
    for idx, rec in enumerate(raw_records):
        pkt_hdr = struct.pack("<IIII", 1000 + idx, 0, len(rec), len(rec))
        chunks.append(pkt_hdr + rec)
    return b"".join(chunks)


def _make_in_0x06_capabilities(
    product_id: int = 0x10,
    fw_major: int = 5,
    fw_minor: int = 6,
    channels: int = 3,
    analog_inputs: int = 2,
    input_flags: int = 0x81,
) -> bytes:
    buf = bytearray(64)
    buf[0] = 0x06
    buf[1] = product_id
    buf[2] = fw_major
    buf[3] = fw_minor
    buf[4] = 50
    buf[5] = channels
    buf[13] = analog_inputs
    buf[14] = input_flags
    struct.pack_into("<HH", buf, 15, 5, 83)
    return bytes(buf)


def _make_in_0x05_state(
    preset: int = 1,
    volume_centi_db: int = -3000,
    byte6: int = 0x01,
    byte11: int = 0x02,
    byte27: int = 0x03,
    byte31: int = 0x00,
    byte36: int = 0x01,
    preset_bytes: tuple[int, int, int] = (0x11, 0x12, 0x11),
    fir_bytes: tuple[int, int, int] = (0x80, 0x00, 0x00),
) -> bytes:
    buf = bytearray(64)
    buf[0] = 0x05
    buf[1] = 0x01  # Active preset echo (zeroed on OUT)
    buf[2] = preset
    struct.pack_into("<h", buf, 3, volume_centi_db)
    buf[5] = 0xAA  # Scratch (zeroed on OUT)
    buf[6] = byte6
    buf[11] = byte11
    buf[12], buf[13], buf[14] = preset_bytes
    buf[23] = 0x55  # 4-bit EEPROM-commit mask (zeroed on OUT to avoid EEPROM wear)
    buf[26] = 0x77  # Zeroed on OUT
    buf[27] = byte27
    buf[28], buf[29], buf[30] = fir_bytes
    buf[31] = byte31
    buf[35] = 0x31
    buf[36] = byte36
    buf[50] = preset_bytes[preset - 1] & 0x0F
    return bytes(buf)


def _make_sanitized_out_0x05(in_0x05: bytes) -> bytearray:
    out = bytearray(64)
    out[: pcap_tool.SETTINGS_PAYLOAD_LEN] = in_0x05[: pcap_tool.SETTINGS_PAYLOAD_LEN]
    pcap_tool.sanitize_shadow_settings(out)
    return out


def _make_pcapng_block(block_type: int, body: bytes) -> bytes:
    pad_len = (-len(body)) & 3
    padded = body + (b"\x00" * pad_len)
    total_len = 12 + len(padded)
    return struct.pack("<II", block_type, total_len) + padded + struct.pack("<I", total_len)


def _make_pcapng_bytes(
    raw_records: list[tuple[int, bytes]],
    linktype: int = pcap_tool.LINKTYPE_USBPCAP,
    tsresol: int = 6,
) -> bytes:
    # Section Header Block (SHB): byte-order magic + version 1.0 + section_length=-1
    shb_body = struct.pack("<IHHq", 0x1A2B3C4D, 1, 0, -1)
    shb = _make_pcapng_block(0x0A0D0D0A, shb_body)

    # Interface Description Block (IDB) with if_tsresol option (code 9, 1 byte) + end-of-opt
    opt_tsresol = struct.pack("<HHB3x", 9, 1, tsresol)
    opt_end = struct.pack("<HH", 0, 0)
    idb_body = struct.pack("<HHI", linktype, 0, 65535) + opt_tsresol + opt_end
    idb = _make_pcapng_block(0x00000001, idb_body)

    blocks = [shb, idb]
    for ts_ticks, rec in raw_records:
        ts_high = (ts_ticks >> 32) & 0xFFFFFFFF
        ts_low = ts_ticks & 0xFFFFFFFF
        epb_body = struct.pack("<IIIII", 0, ts_high, ts_low, len(rec), len(rec)) + rec
        blocks.append(_make_pcapng_block(0x00000006, epb_body))
    return b"".join(blocks)


class TestGzipAsset(unittest.TestCase):
    def test_compress_bytes_deterministic_header_and_round_trip(self) -> None:
        raw = b"<html><body>UsbAmpControl deterministic asset test</body></html>" * 16
        gz1 = gzip_asset.compress_bytes(raw)
        gz2 = gzip_asset.compress_bytes(raw)
        self.assertEqual(gz1, gz2)
        # ID1=1F, ID2=8B, CM=08, FLG=00 (no FNAME), MTIME=00000000, XFL=02 (max), OS=FF
        self.assertEqual(gz1[:10], b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff")
        self.assertEqual(gzip.decompress(gz1), raw)

    def test_compress_file_and_cli_round_trip(self) -> None:
        raw = b"console.log('hello');\n" * 64
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = pathlib.Path(tmp)
            src = tmp_dir / "asset.js"
            dst = tmp_dir / "nested" / "asset.js.gz"
            src.write_bytes(raw)

            rc = gzip_asset.main([str(src), str(dst)])
            self.assertEqual(rc, 0)
            compressed = dst.read_bytes()
            self.assertEqual(compressed[:10], b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff")
            self.assertEqual(gzip.decompress(compressed), raw)

    def test_compress_file_cleans_up_temp_file_on_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = pathlib.Path(tmp)
            src = tmp_dir / "index.html"
            dst = tmp_dir / "index.html.gz"
            src.write_bytes(b"<!doctype html><title>Test</title>")

            with mock.patch("os.replace", side_effect=OSError("simulated replace failure")):
                with self.assertRaises(OSError):
                    gzip_asset.compress_file(src, dst)

            leftovers = [p.name for p in tmp_dir.iterdir() if p.name != "index.html"]
            self.assertEqual(leftovers, [])


class TestDiagPoll(unittest.TestCase):
    def test_build_diag_url_valid(self) -> None:
        self.assertEqual(
            diag_poll.build_diag_url("amp.local"),
            "http://amp.local/api/diag",
        )
        self.assertEqual(
            diag_poll.build_diag_url("amp.local:8080"),
            "http://amp.local:8080/api/diag",
        )
        self.assertEqual(
            diag_poll.build_diag_url("  amp.local:8080/api/diag  "),
            "http://amp.local:8080/api/diag",
        )
        self.assertEqual(
            diag_poll.build_diag_url("http://192.168.1.50/"),
            "http://192.168.1.50/api/diag",
        )
        self.assertEqual(
            diag_poll.build_diag_url("https://amp.local:8443/sub/"),
            "https://amp.local:8443/sub/api/diag",
        )
        self.assertEqual(
            diag_poll.build_diag_url("[::1]:8080"),
            "http://[::1]:8080/api/diag",
        )

    def test_build_diag_url_rejects_invalid_scheme_host_and_port_zero(self) -> None:
        invalid_urls = [
            "",
            "   ",
            "file:///etc/passwd",
            "ftp://amp.local",
            "gopher://amp.local:70",
            "http://",
            "https://",
            "http:///api/diag",
            "http://:8080",
            "amp.local:notaport",
            "http://amp.local:0",
            "amp.local:0",
            "http://amp.local:99999",
        ]
        for bad in invalid_urls:
            with self.subTest(url=bad):
                with self.assertRaises(ValueError):
                    diag_poll.build_diag_url(bad)

    def test_fetch_diag_accepts_valid_and_boundary_payload(self) -> None:
        prefix = b'{"ok":true,"pad":"'
        suffix = b'"}'
        exact_payload = prefix + (b"a" * (diag_poll.MAX_DIAG_RESPONSE_BYTES - len(prefix) - len(suffix))) + suffix
        self.assertEqual(len(exact_payload), diag_poll.MAX_DIAG_RESPONSE_BYTES)

        class _FakeResp(io.BytesIO):
            def __enter__(self) -> "_FakeResp":
                return self

            def __exit__(self, *args: object) -> None:
                self.close()

        read_sizes: list[int | None] = []

        class _TrackingResp(_FakeResp):
            def read(self, size: int | None = -1) -> bytes:
                read_sizes.append(size)
                return super().read(size)

        with mock.patch("urllib.request.OpenerDirector.open", return_value=_TrackingResp(exact_payload)):
            data = diag_poll.fetch_diag("http://amp.local/api/diag", 2.0)

        self.assertTrue(data["ok"])
        self.assertEqual(read_sizes, [diag_poll.MAX_DIAG_RESPONSE_BYTES + 1])

    def test_fetch_diag_rejects_oversized_and_non_object_payload(self) -> None:
        class _FakeResp(io.BytesIO):
            def __enter__(self) -> "_FakeResp":
                return self

            def __exit__(self, *args: object) -> None:
                self.close()

        oversized = b'{"a":"' + (b"x" * diag_poll.MAX_DIAG_RESPONSE_BYTES) + b'"}'
        with mock.patch("urllib.request.OpenerDirector.open", return_value=_FakeResp(oversized)):
            with self.assertRaises(ValueError):
                diag_poll.fetch_diag("http://amp.local/api/diag", 2.0)

        with mock.patch("urllib.request.OpenerDirector.open", return_value=_FakeResp(b"[1, 2, 3]")):
            with self.assertRaises(ValueError):
                diag_poll.fetch_diag("http://amp.local/api/diag", 2.0)

    def test_fetch_diag_rejects_http_redirects(self) -> None:
        followed_paths: list[str] = []

        class _RedirectHandler(http.server.BaseHTTPRequestHandler):
            def do_GET(self) -> None:  # noqa: N802
                if self.path == "/api/diag":
                    self.send_response(302)
                    self.send_header("Location", f"http://127.0.0.1:{self.server.server_port}/redirected")
                    self.end_headers()
                else:
                    followed_paths.append(self.path)
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(b'{"followed":true}')

            def log_message(self, format: str, *args: object) -> None:
                pass

        server = http.server.HTTPServer(("127.0.0.1", 0), _RedirectHandler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/api/diag"
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                diag_poll.fetch_diag(url, 2.0)
            self.assertEqual(ctx.exception.code, 302)
            self.assertEqual(followed_paths, [])
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2.0)

    def test_poll_tracker_anomalies_and_reachability(self) -> None:
        tracker = diag_poll.PollTracker(stack_threshold=512)
        with mock.patch("sys.stdout", new_callable=io.StringIO) as out:
            # Reachability offline dedup + recovery
            tracker.handle_error("t0", "timed out")
            tracker.handle_error("t1", "timed out again")
            self.assertFalse(
                tracker.handle_sample(
                    "t2",
                    {
                        "reset": {"boots": 3, "reason": "POWERON"},
                        "heap": {"min_free": 100000},
                        "stack_min_free": {"httpd": 400, "main": 1024},
                        "power": {"crash_lockout": False, "crash_streak": 0},
                    },
                )
            )
            # No new alerts when metrics unchanged/improved
            self.assertFalse(
                tracker.handle_sample(
                    "t3",
                    {
                        "reset": {"boots": 3, "reason": "POWERON"},
                        "heap": {"min_free": 100500},
                        "stack_min_free": {"httpd": 400, "main": 1024},
                        "power": {"crash_lockout": False, "crash_streak": 0},
                    },
                )
            )
            # Reset detected + new heap low + lower stack watermark + crash lockout edge
            self.assertTrue(
                tracker.handle_sample(
                    "t4",
                    {
                        "reset": {"boots": 4, "reason": "PANIC"},
                        "heap": {"min_free": 90000},
                        "stack_min_free": {"httpd": 320, "main": 1024},
                        "power": {"crash_lockout": True, "crash_streak": 3},
                    },
                )
            )
            # Repeated crash_lockout=True should not emit duplicate alert
            self.assertFalse(
                tracker.handle_sample(
                    "t5",
                    {
                        "reset": {"boots": 4, "reason": "PANIC"},
                        "heap": {"min_free": 90000},
                        "stack_min_free": {"httpd": 350},
                        "power": {"crash_lockout": True, "crash_streak": 3},
                    },
                )
            )

        output = out.getvalue()
        self.assertEqual(output.count("UNREACHABLE:"), 1)
        self.assertEqual(output.count("REACHABLE again"), 1)
        self.assertIn("RESET DETECTED: boots 3 -> 4 (reason=PANIC)", output)
        self.assertIn("HEAP NEW LOW: min_free 100000 -> 90000 bytes", output)
        self.assertIn("LOW STACK: task 'httpd' min_free=400 bytes (< 512)", output)
        self.assertIn("LOW STACK: task 'httpd' min_free=320 bytes (< 512)", output)
        self.assertEqual(output.count("LOW STACK:"), 2)
        self.assertEqual(output.count("CRASH LOCKOUT ACTIVE (crash_streak=3)"), 1)

    def test_poll_tracker_ignores_malformed_sections_and_booleans(self) -> None:
        tracker = diag_poll.PollTracker(stack_threshold=512)
        with mock.patch("sys.stdout", new_callable=io.StringIO) as out:
            # Establish baseline
            self.assertFalse(
                tracker.handle_sample(
                    "t0",
                    {
                        "reset": {"boots": 2, "reason": "POWERON"},
                        "heap": {"min_free": 50000},
                        "stack_min_free": {"httpd": 800},
                        "power": {"crash_lockout": False},
                    },
                )
            )
            # Non-dict sections must not raise AttributeError
            self.assertFalse(
                tracker.handle_sample(
                    "t1",
                    {
                        "reset": "corrupt",
                        "heap": [123],
                        "stack_min_free": 42,
                        "power": "invalid",
                    },
                )
            )
            # JSON booleans and non-finite floats must not trigger false alerts
            self.assertFalse(
                tracker.handle_sample(
                    "t2",
                    {
                        "reset": {"boots": True, "reason": "NONE"},
                        "heap": {"min_free": False},
                        "stack_min_free": {
                            "httpd": False,
                            "main": float("nan"),
                            "usb": float("inf"),
                        },
                        "power": {"crash_lockout": False},
                    },
                )
            )

        self.assertEqual(out.getvalue(), "")
        self.assertEqual(tracker.last_boots, 2)
        self.assertEqual(tracker.min_heap_seen, 50000)
        self.assertEqual(tracker.low_stack_reported, {})

    def test_cli_rejects_bad_scheme(self) -> None:
        with mock.patch("sys.stderr", new_callable=io.StringIO) as err:
            rc = diag_poll.main(["file:///etc/passwd", "--count", "1"])
        self.assertEqual(rc, 2)
        self.assertIn("Unsupported URL scheme", err.getvalue())


class TestAnalyzeHypexPcap(unittest.TestCase):
    def test_truncated_pcap_returns_empty_without_struct_error(self) -> None:
        # 12..23 byte payloads previously bypassed len(data) < 12 and crashed _read_pcap()
        for length in (0, 4, 11, 12, 16, 23):
            raw = struct.pack("<I", 0xA1B2C3D4)[:length].ljust(length, b"\x00")
            self.assertEqual(pcap_tool._read_pcap(raw), [])
            with tempfile.NamedTemporaryFile(delete=False, suffix=".pcap") as tmp:
                tmp.write(raw)
                tmp_path = tmp.name
            try:
                self.assertEqual(pcap_tool.load_capture(tmp_path), [])
            finally:
                os.unlink(tmp_path)

    def test_invalid_pcap_magic_and_linktype_raise_value_error(self) -> None:
        bad_magic = b"\x01\x02\x03\x04" + (b"\x00" * 20)
        with self.assertRaises(ValueError):
            pcap_tool._read_pcap(bad_magic)

        bad_linktype = _make_pcap_bytes([], linktype=1)
        with self.assertRaises(ValueError):
            pcap_tool._read_pcap(bad_linktype)

    def test_fir_channel_limit_mask(self) -> None:
        self.assertEqual(pcap_tool.fir_channel_limit_mask(1), 0x01)
        self.assertEqual(pcap_tool.fir_channel_limit_mask(2), 0x03)
        self.assertEqual(pcap_tool.fir_channel_limit_mask(3), 0x07)
        self.assertEqual(pcap_tool.fir_channel_limit_mask(0), 0x07)
        self.assertEqual(pcap_tool.fir_channel_limit_mask(4), 0x07)

    def test_masked_bytes_6_11_27_produce_no_false_positive_divergences(self) -> None:
        # IN 0x05 carries upper bits in bytes 6 (0x78), 11 (0xF0), 27 (0xF0), 31 (0xF8), 36 (0x04)
        in_cap = _make_in_0x06_capabilities(channels=3)
        in_state = _make_in_0x05_state(
            byte6=0x53,   # bits 0..2 = 0x03, masked bits 3..6 = 0x50
            byte11=0xA5,  # low nibble = 0x05, masked upper nibble = 0xA0
            byte27=0xC2,  # low nibble = 0x02, masked upper nibble = 0xC0
            byte31=0xF0,  # bits 0..2 = 0x00, masked upper bits = 0xF0
            byte36=0x05,  # bit 2 set (cleared on OUT)
        )
        out_state = _make_sanitized_out_0x05(in_state)
        out_state[6] |= 0x80  # Toggle mute

        packets = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, in_cap),
            pcap_tool.UsbPacket(2, 0.1, 1, 5, 0x81, 1, True, 0, 0, None, in_state),
            pcap_tool.UsbPacket(3, 0.2, 1, 5, 0x01, 1, False, 0, 0, None, bytes(out_state)),
        ]
        report = pcap_tool.audit_hypex_traffic(packets, (1, 5), None)
        self.assertEqual(report["divergences"], [])
        self.assertEqual(report["out_0x05_count"], 1)
        self.assertEqual(report["replay_exact_matches"], 1)

    def test_invalid_changes_in_bytes_6_11_27_are_reported_as_divergences(self) -> None:
        in_state = _make_in_0x05_state(byte6=0x11, byte11=0x23, byte27=0x45)
        out_state = _make_sanitized_out_0x05(in_state)
        out_state[6] = 0x12   # Changed low bit 0..2 AND kept masked bit 4
        out_state[11] = 0x14  # Changed low nibble AND kept upper nibble
        out_state[27] = 0x26  # Changed low nibble AND kept upper nibble

        packets = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, in_state),
            pcap_tool.UsbPacket(2, 0.1, 1, 5, 0x01, 1, False, 0, 0, None, bytes(out_state)),
        ]
        report = pcap_tool.audit_hypex_traffic(packets, (1, 5), None)
        joined = "\n".join(report["divergences"])
        self.assertIn("byte[6] lower bits [0..2] changed", joined)
        self.assertIn("byte[6] masked bits [3..6] non-zero", joined)
        self.assertIn("byte[11] (system option flags) low nibble [0..3] changed", joined)
        self.assertIn("byte[11] (system option flags) upper nibble [4..7] non-zero", joined)
        self.assertIn("byte[27] (digital channel select) low nibble [0..3] changed", joined)
        self.assertIn("byte[27] (digital channel select) upper nibble [4..7] non-zero", joined)

    def test_output_fir_replay_respects_channel_limit_mask(self) -> None:
        # 1-channel amp (e.g., FA251): IN 0x05 has bits 4..6 all set (0x70), Output FIR mode for P1
        in_cap = _make_in_0x06_capabilities(channels=1, analog_inputs=3, input_flags=0x80)
        in_state = _make_in_0x05_state(
            byte31=0x01,
            preset_bytes=(0x11, 0x12, 0x13),
            fir_bytes=(0x70, 0x00, 0x00),
        )
        # hypex_codec.c masks loaded channels with fir_channel_limit_mask(1) == 0x01 -> enable bit 0 only
        out_state = _make_sanitized_out_0x05(in_state)
        out_state[28] = 0x71

        packets = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, in_cap),
            pcap_tool.UsbPacket(2, 0.1, 1, 5, 0x81, 1, True, 0, 0, None, in_state),
            pcap_tool.UsbPacket(3, 0.2, 1, 5, 0x01, 1, False, 0, 0, None, bytes(out_state)),
        ]
        report = pcap_tool.audit_hypex_traffic(packets, (1, 5), None)
        self.assertEqual(report["divergences"], [])
        self.assertEqual(report["replay_exact_matches"], 1)

        # Decode with amp_channels=1 ignores ch2/ch3 loaded bits (0x60)
        in_no_ch1 = _make_in_0x05_state(byte31=0x01, fir_bytes=(0x60, 0x00, 0x00))
        dec = pcap_tool.decode_state_0x05(in_no_ch1, amp_channels=1)
        self.assertFalse(dec["preset_configs"][0]["fir_loaded"])

    def test_cli_fail_on_divergence_flag(self) -> None:
        in_state = _make_in_0x05_state()
        ok_out = bytes(_make_sanitized_out_0x05(in_state))
        bad_out = bytearray(ok_out)
        bad_out[60] = 0xFF  # Non-zero telemetry tail triggers divergence

        clean_pcap = _make_pcap_bytes(
            [
                _make_usbpcap_interrupt_record(1, 5, 0x81, True, in_state),
                _make_usbpcap_interrupt_record(1, 5, 0x01, False, ok_out),
            ]
        )
        bad_pcap = _make_pcap_bytes(
            [
                _make_usbpcap_interrupt_record(1, 5, 0x81, True, in_state),
                _make_usbpcap_interrupt_record(1, 5, 0x01, False, bytes(bad_out)),
            ]
        )

        with tempfile.TemporaryDirectory() as tmp:
            clean_path = os.path.join(tmp, "clean.pcap")
            bad_path = os.path.join(tmp, "bad.pcap")
            json_path = os.path.join(tmp, "report.json")
            pathlib.Path(clean_path).write_bytes(clean_pcap)
            pathlib.Path(bad_path).write_bytes(bad_pcap)

            with mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(pcap_tool.main([clean_path, "--fail-on-divergence"]), 0)
                self.assertEqual(pcap_tool.main([bad_path, "--json", json_path]), 0)
                self.assertEqual(pcap_tool.main([bad_path, "--fail-on-divergence"]), 1)

            saved = json.loads(pathlib.Path(json_path).read_text(encoding="utf-8"))
            self.assertGreater(len(saved["divergences"]), 0)

    def test_pcapng_shb_idb_epb_parsing(self) -> None:
        in_state = _make_in_0x05_state(preset=2, volume_centi_db=-1250)
        ok_out = bytes(_make_sanitized_out_0x05(in_state))
        rec1 = _make_usbpcap_interrupt_record(1, 7, 0x81, True, in_state)
        rec2 = _make_usbpcap_interrupt_record(1, 7, 0x01, False, ok_out)
        pcapng_bytes = _make_pcapng_bytes(
            [(1_000_000, rec1), (1_250_000, rec2)],
            linktype=pcap_tool.LINKTYPE_USBPCAP,
            tsresol=6,
        )

        with tempfile.NamedTemporaryFile(delete=False, suffix=".pcapng") as tmp:
            tmp.write(pcapng_bytes)
            tmp_path = tmp.name
        try:
            packets = pcap_tool.load_capture(tmp_path)
        finally:
            os.unlink(tmp_path)

        self.assertEqual(len(packets), 2)
        self.assertEqual(packets[0].bus, 1)
        self.assertEqual(packets[0].dev_addr, 7)
        self.assertEqual(packets[0].ep_addr, 0x81)
        self.assertTrue(packets[0].is_from_device)
        self.assertEqual(packets[0].payload, in_state)
        self.assertAlmostEqual(packets[0].timestamp_s, 0.0, places=6)
        self.assertEqual(packets[1].ep_addr, 0x01)
        self.assertFalse(packets[1].is_from_device)
        self.assertEqual(packets[1].payload, ok_out)
        self.assertAlmostEqual(packets[1].timestamp_s, 0.25, places=6)

    def test_pcap_global_header_unsigned_snaplen(self) -> None:
        # Snaplen >= 0x80000000 must unpack cleanly as unsigned without negative values
        global_hdr = struct.pack(
            "<IHHiIII",
            0xA1B2C3D4,
            2,
            4,
            0,
            0,
            0x80000000,
            pcap_tool.LINKTYPE_USBPCAP,
        )
        in_state = _make_in_0x05_state()
        rec = _make_usbpcap_interrupt_record(1, 5, 0x81, True, in_state)
        pkt_hdr = struct.pack("<IIII", 100, 0, len(rec), len(rec))
        packets = pcap_tool._read_pcap(global_hdr + pkt_hdr + rec)
        self.assertEqual(len(packets), 1)
        self.assertEqual(packets[0].payload, in_state)

    def test_in_0x66_product_code_parsing(self) -> None:
        in_cap_213 = _make_in_0x06_capabilities(product_id=0x10, channels=3)
        in_66_fa253 = bytearray(64)
        in_66_fa253[0] = 0x66
        in_66_fa253[11] = 0x20 | 6  # code_idx=6 -> FA253

        in_66_unknown = bytearray(64)
        in_66_unknown[0] = 0x66
        in_66_unknown[11] = 0x1F  # 0x1F -> Unknown

        packets_213 = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, in_cap_213),
            pcap_tool.UsbPacket(2, 0.1, 1, 5, 0x81, 1, True, 0, 0, None, bytes(in_66_fa253)),
            pcap_tool.UsbPacket(3, 0.2, 1, 5, 0x81, 1, True, 0, 0, None, bytes(in_66_unknown)),
        ]
        report_213 = pcap_tool.audit_hypex_traffic(packets_213, (1, 5), None)
        self.assertEqual(report_213["divergences"], [])
        self.assertEqual(report_213["timeline"][1]["product_code"], "FA253")
        self.assertEqual(report_213["timeline"][2]["product_code"], "Unknown")
        self.assertEqual(report_213["device_capabilities"]["product_code"], "Unknown")

        # DSP3-224 fallback via buf[12] when no prior IN 0x06
        in_66_224 = bytearray(64)
        in_66_224[0] = 0x66
        in_66_224[11] = 2  # DSP3_224_Bare
        in_66_224[12] = 0x20
        packets_224 = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, bytes(in_66_224)),
        ]
        report_224 = pcap_tool.audit_hypex_traffic(packets_224, (1, 5), None)
        self.assertEqual(report_224["timeline"][0]["product_code"], "DSP3_224_Bare")

    def test_pre_probe_in_0x06_ignored_and_channels_clamped(self) -> None:
        pre_probe = _make_in_0x06_capabilities(product_id=0x00, fw_major=5, fw_minor=6, channels=3)
        self.assertIsNone(pcap_tool.decode_device_info_0x06(pre_probe))

        # Bootloader mode (fw_major == 0x63) with product_id == 0 is NOT ignored
        bootloader = _make_in_0x06_capabilities(product_id=0x00, fw_major=0x63, fw_minor=1, channels=2)
        bl_cap = pcap_tool.decode_device_info_0x06(bootloader)
        self.assertIsNotNone(bl_cap)
        assert bl_cap is not None
        self.assertEqual(bl_cap["fw_version"], "99.1")

        # Channels > 8 clamped to 0 (matches hypex_codec.c:347)
        bad_ch = _make_in_0x06_capabilities(product_id=0x10, channels=9, analog_inputs=0)
        ch_cap = pcap_tool.decode_device_info_0x06(bad_ch)
        self.assertIsNotNone(ch_cap)
        assert ch_cap is not None
        self.assertEqual(ch_cap["channels"], 0)
        self.assertEqual(ch_cap["supported_sources_mask_int"], 0xFF)

        # In audit_hypex_traffic, pre-probe IN 0x06 does not set or clobber capabilities
        real_cap = _make_in_0x06_capabilities(product_id=0x10, channels=3)
        packets = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, pre_probe),
            pcap_tool.UsbPacket(2, 0.1, 1, 5, 0x81, 1, True, 0, 0, None, real_cap),
            pcap_tool.UsbPacket(3, 0.2, 1, 5, 0x81, 1, True, 0, 0, None, pre_probe),
        ]
        report = pcap_tool.audit_hypex_traffic(packets, (1, 5), None)
        self.assertEqual(report["divergences"], [])
        self.assertEqual(report["device_capabilities"]["product_id_int"], 0x10)
        self.assertEqual(report["device_capabilities"]["channels"], 3)
        self.assertIn("capabilities_ignored", report["timeline"][0])
        self.assertIn("capabilities_ignored", report["timeline"][2])

    def test_set_volume_replay_clears_mute_bit_7(self) -> None:
        # Baseline IN 0x05 is muted (byte6 = 0x81); OUT 0x05 changes volume and clears bit 7
        in_state = _make_in_0x05_state(volume_centi_db=-3000, byte6=0x81)
        out_state = _make_sanitized_out_0x05(in_state)
        struct.pack_into("<h", out_state, 3, -2500)
        out_state[6] &= 0x7F  # Matches hypex_codec.c:111

        packets = [
            pcap_tool.UsbPacket(1, 0.0, 1, 5, 0x81, 1, True, 0, 0, None, in_state),
            pcap_tool.UsbPacket(2, 0.1, 1, 5, 0x01, 1, False, 0, 0, None, bytes(out_state)),
        ]
        report = pcap_tool.audit_hypex_traffic(packets, (1, 5), None)
        self.assertEqual(report["divergences"], [])
        self.assertEqual(report["replay_exact_matches"], 1)
        self.assertEqual(report["out_0x05_diffs"][0]["replay_actions"], ["SET_VOLUME(-2500)"])

    def test_cli_corrupt_pcap_returns_exit_code_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bad_magic_path = os.path.join(tmp, "corrupt.pcap")
            bad_link_path = os.path.join(tmp, "wrong_link.pcap")
            pathlib.Path(bad_magic_path).write_bytes(b"\xDE\xAD\xBE\xEF" + (b"\x00" * 20))
            pathlib.Path(bad_link_path).write_bytes(_make_pcap_bytes([], linktype=1))

            for bad_path in (bad_magic_path, bad_link_path):
                with self.subTest(path=bad_path):
                    with mock.patch("sys.stderr", new_callable=io.StringIO) as err:
                        rc = pcap_tool.main([bad_path])
                    self.assertEqual(rc, 2)
                    self.assertIn("failed to load capture", err.getvalue())


if __name__ == "__main__":
    unittest.main()
