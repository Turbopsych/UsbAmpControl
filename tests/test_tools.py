#!/usr/bin/env python3
"""Unit tests for tools/diag_poll.py and tools/analyze_hypex_pcap.py."""

from __future__ import annotations

import io
import json
import os
import pathlib
import struct
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import analyze_hypex_pcap as pcap_tool  # noqa: E402
import diag_poll  # noqa: E402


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
    buf[23] = 0x55  # One-shot trigger (zeroed on OUT)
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

    def test_build_diag_url_rejects_invalid_scheme_and_host(self) -> None:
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

        with mock.patch("urllib.request.urlopen", return_value=_TrackingResp(exact_payload)):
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
        with mock.patch("urllib.request.urlopen", return_value=_FakeResp(oversized)):
            with self.assertRaises(ValueError):
                diag_poll.fetch_diag("http://amp.local/api/diag", 2.0)

        with mock.patch("urllib.request.urlopen", return_value=_FakeResp(b"[1, 2, 3]")):
            with self.assertRaises(ValueError):
                diag_poll.fetch_diag("http://amp.local/api/diag", 2.0)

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


if __name__ == "__main__":
    unittest.main()
