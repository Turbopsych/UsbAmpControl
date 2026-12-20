#!/usr/bin/env python3
"""
Audit Hypex FusionAmp USBPcap (.pcap / .pcapng) captures against main/usb_driver.c.

Features:
  - Pure-Python parser for pcap and pcapng (LINKTYPE_USBPCAP = 249), with optional
    tshark cross-check (--use-tshark).
  - Extracts USB Device, Configuration (including VBUS bMaxPower mA & bmAttributes),
    Interface, HID, Endpoint, and String descriptors.
  - Auto-detects the Hypex FusionAmp USB device address via VID:PID (0x345E:0x03E8)
    or Hypex HID traffic signature (override with --device-addr).
  - Extracts all chronological EP0 Control class/vendor requests, Interrupt OUT 0x01
    (Host -> Amp), and Interrupt IN 0x81 (Amp -> Host) transfers.
  - Diffs every OUT 0x01 report 0x05 write byte-by-byte (0..63) against the most
    recent IN 0x81 0x05 state report, verifying main/usb_driver.c assumptions:
      * Report IDs (0x03, 0x05, 0x06, or unexpected IDs) and 0x06 0x01 capabilities
      * Packet lengths (64-byte interrupt transfers vs short/oversized packets)
      * Cleared read-only/scratch indices [1, 5, 23, 26, 32, 33, 34] in OUT 0x05
      * Settings payload [0..43] (preserving [35..36]) and zeroed telemetry tail [44..63]
      * Bit-exact 64/64-byte replay verification against main/usb_driver.c
      * Preset (byte 2), centi-dB int16 LE volume (bytes 3..4), mute bit (byte 6 bit 7),
        per-preset source & EQ flags (bytes 12..14, including SOURCE_HIGH_LEVEL=3 on 1-way
        models), and active source (byte 50).
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Set, Tuple

HYPEX_VID = 0x345E
HYPEX_PID = 0x03E8

LINKTYPE_USBPCAP = 249

USBPCAP_TRANSFER_ISOCHRONOUS = 0
USBPCAP_TRANSFER_INTERRUPT = 1
USBPCAP_TRANSFER_CONTROL = 2
USBPCAP_TRANSFER_BULK = 3

USBPCAP_CONTROL_STAGE_SETUP = 0
USBPCAP_CONTROL_STAGE_DATA = 1
USBPCAP_CONTROL_STAGE_STATUS = 2
USBPCAP_CONTROL_STAGE_COMPLETE = 3

HYPEX_SOURCE_NAMES: Dict[int, str] = {
    0: "SCAN",
    1: "XLR",
    2: "RCA",
    3: "HIGH_LEVEL",
    4: "SPDIF",
    5: "AES",
    6: "OPT",
    7: "EXT",
}

EXPECTED_ZEROED_OUT_INDICES: Tuple[int, ...] = (
    1, 5, 23, 26, 32, 33, 34, 37, 38, 39, 40, 41, 42, 43
)
SETTINGS_PAYLOAD_LEN = 44
KNOWN_REPORT_IDS: Set[int] = {0x03, 0x05, 0x06, 0x66}
HFD_DIAGNOSTIC_REPORT_IDS: Set[int] = {0x65, 0x67, 0x6A}
DSP3_213_PRODUCT_CODES: Tuple[str, ...] = (
    "Unknown",
    "OEM DSP3-213",
    "FA122",
    "FA123",
    "FA251",
    "FA252",
    "FA253",
    "FA501",
    "FA502",
    "FA503",
)
DSP3_224_PRODUCT_CODES: Tuple[str, ...] = (
    "Unknown",
    "OEM_DSP3_224",
    "DSP3_224_Bare",
    "DSP3_224_Digin",
)


def fir_channel_limit_mask(amp_channels: int) -> int:
    if 1 <= amp_channels <= 3:
        return (1 << amp_channels) - 1
    return 0x07


def sanitize_shadow_settings(sim: bytearray) -> None:
    sim[0] = 0x05
    for z_idx in EXPECTED_ZEROED_OUT_INDICES:
        sim[z_idx] = 0x00
    sim[6] &= 0x87
    sim[11] &= 0x0F
    sim[27] &= 0x0F
    sim[31] &= 0x07
    sim[36] &= 0xFB


@dataclass
class UsbPacket:
    frame_no: int
    timestamp_s: float
    bus: int
    dev_addr: int
    ep_addr: int
    transfer_type: int
    is_from_device: bool
    usbd_status: int
    urb_function: int
    ctrl_stage: Optional[int]
    payload: bytes


@dataclass
class DeviceDescriptors:
    bus: int
    dev_addr: int
    vid: Optional[int] = None
    pid: Optional[int] = None
    bcd_usb: Optional[int] = None
    bcd_device: Optional[int] = None
    max_packet_size0: Optional[int] = None
    num_configurations: Optional[int] = None
    config_value: Optional[int] = None
    bm_attributes: Optional[int] = None
    b_max_power_raw: Optional[int] = None
    b_max_power_ma: Optional[int] = None
    self_powered: Optional[bool] = None
    remote_wakeup: Optional[bool] = None
    interfaces: List[Dict[str, Any]] = field(default_factory=list)
    hid_descriptors: List[Dict[str, Any]] = field(default_factory=list)
    endpoints: List[Dict[str, Any]] = field(default_factory=list)
    strings: List[str] = field(default_factory=list)


# ============================================================================
# 1. PCAP / PCAPNG (LINKTYPE_USBPCAP) Parser
# ============================================================================


def _parse_usbpcap_record(
    frame_no: int, ts_s: float, raw: bytes
) -> Optional[UsbPacket]:
    if len(raw) < 27:
        return None
    (
        header_len,
        _irp_id,
        usbd_status,
        urb_func,
        info,
        bus,
        dev_addr,
        ep_addr,
        xfer_type,
        data_len,
    ) = struct.unpack_from("<HQIHBHHBBI", raw, 0)

    if header_len < 27 or header_len > len(raw):
        return None

    ctrl_stage: Optional[int] = None
    if xfer_type == USBPCAP_TRANSFER_CONTROL and header_len >= 28:
        ctrl_stage = raw[27]

    end_off = min(len(raw), header_len + data_len)
    payload = raw[header_len:end_off]
    is_from_device = bool(info & 0x01)

    return UsbPacket(
        frame_no=frame_no,
        timestamp_s=ts_s,
        bus=bus,
        dev_addr=dev_addr,
        ep_addr=ep_addr,
        transfer_type=xfer_type,
        is_from_device=is_from_device,
        usbd_status=usbd_status,
        urb_function=urb_func,
        ctrl_stage=ctrl_stage,
        payload=payload,
    )


def _read_pcap(data: bytes) -> List[UsbPacket]:
    if len(data) < 24:
        return []
    magic_le = struct.unpack_from("<I", data, 0)[0]
    if magic_le == 0xA1B2C3D4:
        endian = "<"
        ns_scale = 1e-6
    elif magic_le == 0xA1B23C4D:
        endian = "<"
        ns_scale = 1e-9
    elif magic_le == 0xD4C3B2A1:
        endian = ">"
        ns_scale = 1e-6
    elif magic_le == 0x4D3CB2A1:
        endian = ">"
        ns_scale = 1e-9
    else:
        raise ValueError(f"Unsupported pcap magic: 0x{magic_le:08X}")

    _ver_maj, _ver_min, _thiszone, _sigfigs, _snaplen, network = struct.unpack_from(
        f"{endian}HHiIII", data, 4
    )
    if network != LINKTYPE_USBPCAP:
        raise ValueError(
            f"Unsupported pcap linktype {network} (expected {LINKTYPE_USBPCAP} = USBPcap)."
        )

    packets: List[UsbPacket] = []
    offset = 24
    frame_no = 0
    t0: Optional[float] = None

    while offset + 16 <= len(data):
        ts_sec, ts_sub, incl_len, _orig_len = struct.unpack_from(
            f"{endian}IIII", data, offset
        )
        offset += 16
        if offset + incl_len > len(data):
            break
        raw_pkt = data[offset : offset + incl_len]
        offset += incl_len
        frame_no += 1

        abs_ts = float(ts_sec) + float(ts_sub) * ns_scale
        if t0 is None:
            t0 = abs_ts
        pkt = _parse_usbpcap_record(frame_no, abs_ts - t0, raw_pkt)
        if pkt is not None:
            packets.append(pkt)

    return packets


def _parse_if_tsresol(options_raw: bytes, endian: str) -> float:
    offset = 0
    while offset + 4 <= len(options_raw):
        opt_code, opt_len = struct.unpack_from(f"{endian}HH", options_raw, offset)
        offset += 4
        if opt_code == 0:
            break
        val = options_raw[offset : offset + opt_len]
        padded_len = (opt_len + 3) & ~3
        offset += padded_len
        if opt_code == 9 and len(val) >= 1:
            resol = val[0]
            if resol & 0x80:
                return float(2 ** -(resol & 0x7F))
            return float(10 ** -resol)
    return 1e-6


def _read_pcapng(data: bytes) -> List[UsbPacket]:
    packets: List[UsbPacket] = []
    offset = 0
    endian = "<"
    if_linktypes: List[int] = []
    if_tsresols: List[float] = []
    frame_no = 0
    t0: Optional[float] = None

    while offset + 8 <= len(data):
        block_type = struct.unpack_from(f"{endian}I", data, offset)[0]
        if block_type == 0x0A0D0D0A:
            if offset + 12 > len(data):
                break
            bom = struct.unpack_from("<I", data, offset + 8)[0]
            if bom == 0x1A2B3C4D:
                endian = "<"
            elif bom == 0x4D3C2B1A:
                endian = ">"
            else:
                raise ValueError(f"Invalid pcapng byte-order magic: 0x{bom:08X}")
            block_len = struct.unpack_from(f"{endian}I", data, offset + 4)[0]
            if_linktypes = []
            if_tsresols = []
        else:
            block_len = struct.unpack_from(f"{endian}I", data, offset + 4)[0]

        if block_len < 12 or offset + block_len > len(data):
            break

        body = data[offset + 8 : offset + block_len - 4]

        if block_type == 0x00000001 and len(body) >= 8:  # IDB
            link_type, _reserved, _snap_len = struct.unpack_from(
                f"{endian}HHI", body, 0
            )
            ts_resol = _parse_if_tsresol(body[8:], endian)
            if_linktypes.append(link_type)
            if_tsresols.append(ts_resol)

        elif block_type == 0x00000006 and len(body) >= 20:  # EPB
            if_id, ts_high, ts_low, cap_len, _orig_len = struct.unpack_from(
                f"{endian}IIIII", body, 0
            )
            raw_pkt = body[20 : 20 + cap_len]
            frame_no += 1
            if if_id < len(if_linktypes) and if_linktypes[if_id] == LINKTYPE_USBPCAP:
                resol = if_tsresols[if_id] if if_id < len(if_tsresols) else 1e-6
                abs_ts = float((ts_high << 32) | ts_low) * resol
                if t0 is None:
                    t0 = abs_ts
                pkt = _parse_usbpcap_record(frame_no, abs_ts - t0, raw_pkt)
                if pkt is not None:
                    packets.append(pkt)

        offset += block_len

    return packets


def load_capture(path: str) -> List[UsbPacket]:
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 12:
        return []
    first_word = struct.unpack_from("<I", data, 0)[0]
    if first_word == 0x0A0D0D0A:
        return _read_pcapng(data)
    return _read_pcap(data)


# ============================================================================
# 2. USB Descriptor Extraction & Device Auto-Detection
# ============================================================================


def _parse_config_descriptor_tree(cfg_bytes: bytes, desc: DeviceDescriptors) -> None:
    if len(cfg_bytes) < 9 or cfg_bytes[1] != 0x02:
        return
    (
        _b_len,
        _b_type,
        w_total_len,
        _num_if,
        b_cfg_val,
        _i_cfg,
        bm_attr,
        b_max_power,
    ) = struct.unpack_from("<BBHBBBBB", cfg_bytes, 0)

    is_usb3 = (desc.bcd_usb or 0x0200) >= 0x0300
    unit_ma = 8 if is_usb3 else 2

    desc.config_value = b_cfg_val
    desc.bm_attributes = bm_attr
    desc.b_max_power_raw = b_max_power
    desc.b_max_power_ma = b_max_power * unit_ma
    desc.self_powered = bool(bm_attr & 0x40)
    desc.remote_wakeup = bool(bm_attr & 0x20)

    desc.interfaces.clear()
    desc.hid_descriptors.clear()
    desc.endpoints.clear()

    total = min(len(cfg_bytes), w_total_len)
    off = cfg_bytes[0]
    cur_if: Optional[int] = None
    cur_alt: Optional[int] = None

    while off + 2 <= total:
        d_len = cfg_bytes[off]
        d_type = cfg_bytes[off + 1]
        if d_len < 2 or off + d_len > total:
            break
        chunk = cfg_bytes[off : off + d_len]

        if d_type == 0x04 and d_len >= 9:  # Interface
            if_num, alt, num_ep, if_cls, if_sub, if_proto, _i_if = struct.unpack_from(
                "<BBBBBBB", chunk, 2
            )
            cur_if = if_num
            cur_alt = alt
            desc.interfaces.append(
                {
                    "bInterfaceNumber": if_num,
                    "bAlternateSetting": alt,
                    "bNumEndpoints": num_ep,
                    "bInterfaceClass": if_cls,
                    "bInterfaceSubClass": if_sub,
                    "bInterfaceProtocol": if_proto,
                }
            )
        elif d_type == 0x21 and d_len >= 9:  # HID Class Descriptor
            bcd_hid, country, num_desc, rpt_type, rpt_len = struct.unpack_from(
                "<HBBBH", chunk, 2
            )
            desc.hid_descriptors.append(
                {
                    "interface": cur_if,
                    "bcdHID": f"0x{bcd_hid:04X}",
                    "bCountryCode": country,
                    "bNumDescriptors": num_desc,
                    "reportDescriptorType": f"0x{rpt_type:02X}",
                    "wDescriptorLength": rpt_len,
                }
            )
        elif d_type == 0x05 and d_len >= 7:  # Endpoint
            ep_addr, bm_ep_attr, w_mps, b_interval = struct.unpack_from(
                "<BBHB", chunk, 2
            )
            xfer_names = {0: "CONTROL", 1: "ISOCHRONOUS", 2: "BULK", 3: "INTERRUPT"}
            desc.endpoints.append(
                {
                    "interface": cur_if,
                    "alt": cur_alt,
                    "bEndpointAddress": f"0x{ep_addr:02X}",
                    "direction": "IN" if (ep_addr & 0x80) else "OUT",
                    "transferType": xfer_names.get(bm_ep_attr & 0x03, "UNKNOWN"),
                    "wMaxPacketSize": w_mps & 0x07FF,
                    "bInterval": b_interval,
                }
            )

        off += d_len


def extract_all_descriptors(
    packets: List[UsbPacket],
) -> Dict[Tuple[int, int], DeviceDescriptors]:
    devs: Dict[Tuple[int, int], DeviceDescriptors] = {}
    last_setup: Dict[Tuple[int, int], Tuple[int, int]] = {}

    for pkt in packets:
        if pkt.transfer_type != USBPCAP_TRANSFER_CONTROL:
            continue
        key = (pkt.bus, pkt.dev_addr)
        if pkt.ctrl_stage == USBPCAP_CONTROL_STAGE_SETUP and len(pkt.payload) >= 8:
            last_setup[key] = (pkt.payload[0], pkt.payload[1])
            continue
        if not pkt.is_from_device or len(pkt.payload) < 4:
            continue
        if key in last_setup and last_setup[key] != (0x80, 0x06):
            continue

        b_len = pkt.payload[0]
        b_type = pkt.payload[1]

        if b_type == 0x01 and b_len == 18 and len(pkt.payload) >= 18:
            (
                _l,
                _t,
                bcd_usb,
                _d_cls,
                _d_sub,
                _d_proto,
                mps0,
                vid,
                pid,
                bcd_dev,
                _i_mfg,
                _i_prod,
                _i_ser,
                num_cfg,
            ) = struct.unpack_from("<BBHBBBBHHHBBBB", pkt.payload, 0)
            d = devs.setdefault(key, DeviceDescriptors(bus=pkt.bus, dev_addr=pkt.dev_addr))
            d.vid = vid
            d.pid = pid
            d.bcd_usb = bcd_usb
            d.bcd_device = bcd_dev
            d.max_packet_size0 = mps0
            d.num_configurations = num_cfg

        elif b_type == 0x02 and b_len == 9 and len(pkt.payload) >= 9:
            d = devs.setdefault(key, DeviceDescriptors(bus=pkt.bus, dev_addr=pkt.dev_addr))
            # Prefer full configuration descriptor over 9-byte short header
            if len(pkt.payload) > 9 or d.b_max_power_ma is None:
                _parse_config_descriptor_tree(pkt.payload, d)

        elif b_type == 0x03 and b_len >= 4 and len(pkt.payload) >= b_len:
            raw_str = pkt.payload[2:b_len]
            # Filter out LANGID table (e.g. 0x0409)
            if b_len > 4 or (len(raw_str) == 2 and raw_str != b"\x09\x04"):
                try:
                    decoded = raw_str.decode("utf-16le", errors="replace").rstrip("\x00")
                    if decoded and all(0x20 <= ord(c) <= 0x7E for c in decoded):
                        d = devs.setdefault(
                            key, DeviceDescriptors(bus=pkt.bus, dev_addr=pkt.dev_addr)
                        )
                        if decoded not in d.strings:
                            d.strings.append(decoded)
                except Exception:
                    pass

    return devs


def select_hypex_device(
    packets: List[UsbPacket],
    descriptors: Dict[Tuple[int, int], DeviceDescriptors],
    forced_addr: Optional[int],
    forced_bus: Optional[int],
    vid: int,
    pid: int,
) -> Optional[Tuple[int, int]]:
    if forced_addr is not None:
        for (bus, addr) in descriptors:
            if addr == forced_addr and (forced_bus is None or bus == forced_bus):
                return (bus, addr)
        for pkt in packets:
            if pkt.dev_addr == forced_addr and (forced_bus is None or pkt.bus == forced_bus):
                return (pkt.bus, pkt.dev_addr)
        return (forced_bus or 0, forced_addr)

    # 1. Exact VID:PID match from captured descriptors
    for key, d in descriptors.items():
        if d.vid == vid and d.pid == pid:
            if forced_bus is None or key[0] == forced_bus:
                return key

    # 2. Heuristic fallback: Interrupt traffic on EP 0x01 / 0x81 with 64-byte Hypex reports
    candidates: Dict[Tuple[int, int], int] = {}
    for pkt in packets:
        if forced_bus is not None and pkt.bus != forced_bus:
            continue
        if pkt.transfer_type == USBPCAP_TRANSFER_INTERRUPT and pkt.ep_addr in (0x01, 0x81):
            if len(pkt.payload) == 64 and pkt.payload[0] in KNOWN_REPORT_IDS:
                key = (pkt.bus, pkt.dev_addr)
                candidates[key] = candidates.get(key, 0) + 1
    if candidates:
        return max(candidates.items(), key=lambda kv: kv[1])[0]

    return None


# ============================================================================
# 3. Hypex 64-Byte HID Codec & Divergence Analyzer
# ============================================================================


def decode_source(val: int) -> str:
    return HYPEX_SOURCE_NAMES.get(val, f"UNKNOWN({val})")


def decode_state_0x05(buf: bytes, amp_channels: int = 0) -> Dict[str, Any]:
    if len(buf) < 32:
        return {"truncated_len": len(buf)}

    preset = buf[2]
    vol_centi = struct.unpack_from("<h", buf, 3)[0]
    vol_db = vol_centi / 100.0
    is_muted = bool(buf[6] & 0x80)
    byte6_other = buf[6] & 0x7F

    presets = []
    mode_bits = buf[31]
    ch_limit = fir_channel_limit_mask(amp_channels)
    for idx in range(3):
        b = buf[12 + idx]
        fir_raw = buf[28 + idx]
        is_out_fir = bool(mode_bits & (1 << idx))
        if is_out_fir:
            fir_ld_mask = (fir_raw >> 4) & ch_limit
            fir_en_mask = (fir_raw & 0x07) & fir_ld_mask
            fir_loaded = fir_ld_mask != 0
            fir_on = fir_en_mask != 0
        else:
            fir_loaded = bool(fir_raw & 0x80)
            fir_on = fir_loaded and bool(fir_raw & 0x08)
            fir_ld_mask = 1 if fir_loaded else 0
            fir_en_mask = 1 if fir_on else 0
        presets.append(
            {
                "preset": idx + 1,
                "raw": f"0x{b:02X}",
                "source": decode_source(b & 0x0F),
                "source_id": b & 0x0F,
                "eq_on": bool(b & 0x10),
                "upper_bits": f"0x{(b & 0xE0):02X}",
                "fir_raw": f"0x{fir_raw:02X}",
                "fir_mode": "OUTPUT" if is_out_fir else "INPUT",
                "fir_loaded": fir_loaded,
                "fir_on": fir_on,
                "fir_loaded_mask": fir_ld_mask,
                "fir_enabled_mask": fir_en_mask,
            }
        )

    cur_src = buf[50] if len(buf) > 50 else None
    return {
        "report_id": f"0x{buf[0]:02X}",
        "byte1": f"0x{buf[1]:02X}",
        "preset": preset,
        "volume_centi_db": vol_centi,
        "volume_db": round(vol_db, 2),
        "byte5": f"0x{buf[5]:02X}",
        "is_muted": is_muted,
        "byte6_low7": f"0x{byte6_other:02X}",
        "preset_configs": presets,
        "byte23": f"0x{buf[23]:02X}",
        "byte26": f"0x{buf[26]:02X}",
        "bytes_27_31": buf[27:32].hex(" "),
        "current_source": decode_source(cur_src) if cur_src is not None else "N/A",
        "current_source_raw": cur_src,
    }


def decode_filter_name_0x03(buf: bytes) -> str:
    if len(buf) <= 2:
        return ""
    raw = buf[2:32]
    end = len(raw)
    for idx, b in enumerate(raw):
        if b in (0x00, 0xFF):
            end = idx
            break
    return raw[:end].decode("utf-8", errors="replace")


def decode_device_info_0x06(buf: bytes) -> Optional[Dict[str, Any]]:
    if len(buf) < 16:
        return {"truncated_len": len(buf)}
    product_id = buf[1]
    fw_major = buf[2]
    if product_id == 0x00 and fw_major != 0x63:
        return None
    fw_minor = buf[3]
    fw_build = buf[4]
    channels = buf[5] if buf[5] <= 8 else 0
    analog_inputs = buf[13]
    input_flags = buf[14]
    has_digital = bool(input_flags & 0x01)
    fw_supports_fir = (fw_major > 5) or (fw_major == 5 and fw_minor > 0)
    fir_capable = fw_supports_fir and bool(input_flags & 0x80)
    bundle_ver: Optional[str] = None
    if len(buf) >= 19:
        b_maj, b_min = struct.unpack_from("<HH", buf, 15)
        if b_maj > 0:
            bundle_ver = f"{b_maj}.{b_min}"

    mask = 0xFF
    if 1 <= analog_inputs <= 3:
        mask = 1 << 0
        for s in range(1, analog_inputs + 1):
            mask |= 1 << s
        if has_digital:
            for s in (4, 5, 6, 7):
                mask |= 1 << s
    elif channels == 1:
        mask = 0x0F
    elif channels in (2, 3):
        mask = 0xF7

    supported = [decode_source(s) for s in range(8) if (mask & (1 << s))]
    return {
        "product_id": f"0x{product_id:02X}",
        "product_id_int": product_id,
        "fw_version": f"{fw_major}.{fw_minor}",
        "fw_build": fw_build,
        "bundle_version": bundle_ver,
        "channels": channels,
        "analog_inputs": analog_inputs,
        "has_digital_inputs": has_digital,
        "fir_capable": fir_capable,
        "supported_sources_mask": f"0x{mask:02X}",
        "supported_sources_mask_int": mask,
        "supported_sources": supported,
    }


def hex_dump_64(buf: bytes, indent: str = "    ") -> str:
    lines = []
    for row in range(0, len(buf), 16):
        chunk = buf[row : row + 16]
        hex_part = " ".join(f"{b:02X}" for b in chunk)
        ascii_part = "".join(chr(b) if 0x20 <= b <= 0x7E else "." for b in chunk)
        lines.append(f"{indent}[{row:02d}..{row + len(chunk) - 1:02d}] {hex_part:<47}  |{ascii_part}|")
    return "\n".join(lines)


def audit_hypex_traffic(
    packets: List[UsbPacket],
    target: Tuple[int, int],
    desc: Optional[DeviceDescriptors],
) -> Dict[str, Any]:
    bus, dev_addr = target
    divergences: List[str] = []
    notes: List[str] = []
    timeline: List[Dict[str, Any]] = []
    out_0x05_diffs: List[Dict[str, Any]] = []

    # 1. Audit descriptors vs main/usb_driver.c
    if desc is not None:
        if desc.b_max_power_ma is not None and desc.b_max_power_ma > 500:
            divergences.append(
                f"VBUS bMaxPower is {desc.b_max_power_ma} mA (> 500 mA USB 2.0 OTG limit)."
            )
        ep_addrs = {ep["bEndpointAddress"]: ep for ep in desc.endpoints}
        if "0x01" not in ep_addrs or "0x81" not in ep_addrs:
            divergences.append(
                f"Descriptor endpoints {list(ep_addrs.keys())} missing expected 0x01 OUT / 0x81 IN."
            )
        else:
            mps_in = ep_addrs["0x81"]["wMaxPacketSize"]
            mps_out = ep_addrs["0x01"]["wMaxPacketSize"]
            if mps_in == 0 or (64 % mps_in) != 0:
                divergences.append(
                    f"IN 0x81 wMaxPacketSize={mps_in} does not evenly divide 64-byte HYPEX_PACKET_SIZE."
                )
            if mps_out == 0:
                divergences.append("OUT 0x01 wMaxPacketSize is 0.")

    last_in_0x05: Optional[bytes] = None
    last_in_0x05_frame: Optional[int] = None
    prev_in_0x05: Optional[bytes] = None
    shadow_settings: Optional[bytearray] = None
    device_capabilities: Optional[Dict[str, Any]] = None
    eeprom_model_name: Optional[str] = None
    last_out_0x65_addr: Optional[int] = None
    replay_exact_matches = 0
    dynamic_tail_bytes_in_0x05: Set[int] = set()
    unexpected_report_ids: Set[int] = set()
    ctrl_Setup_last: Optional[bytes] = None

    for pkt in packets:
        if pkt.bus != bus or pkt.dev_addr != dev_addr:
            continue

        # Check EP0 class/vendor control requests (e.g. HID SET_REPORT / SET_IDLE)
        if pkt.transfer_type == USBPCAP_TRANSFER_CONTROL:
            if pkt.ctrl_stage == USBPCAP_CONTROL_STAGE_SETUP and len(pkt.payload) >= 8:
                ctrl_Setup_last = pkt.payload[:8]
                bm_req, b_req, w_val, w_idx, w_len = struct.unpack_from(
                    "<BBHHH", ctrl_Setup_last, 0
                )
                req_type = (bm_req >> 5) & 0x03
                if req_type in (1, 2):  # Class or Vendor request
                    entry = {
                        "frame": pkt.frame_no,
                        "time_s": round(pkt.timestamp_s, 6),
                        "dir": "CTRL_SETUP",
                        "bmRequestType": f"0x{bm_req:02X}",
                        "bRequest": f"0x{b_req:02X}",
                        "wValue": f"0x{w_val:04X}",
                        "wIndex": f"0x{w_idx:04X}",
                        "wLength": w_len,
                    }
                    timeline.append(entry)
                    # Standard HID SET_IDLE (0x0A) on enumeration is normal from Windows HID
                    if not (bm_req == 0x21 and b_req == 0x0A):
                        notes.append(
                            f"Frame #{pkt.frame_no}: EP0 Class/Vendor Control request "
                            f"bmRequestType=0x{bm_req:02X} bRequest=0x{b_req:02X} "
                            f"wValue=0x{w_val:04X} wIndex=0x{w_idx:04X} wLength={w_len}"
                        )
            continue

        if pkt.transfer_type != USBPCAP_TRANSFER_INTERRUPT:
            continue

        # Interrupt OUT 0x01 carries payload on Host->Device request (!is_from_device)
        # Interrupt IN 0x81 carries payload on Device->Host completion (is_from_device)
        is_out = (pkt.ep_addr == 0x01) and (not pkt.is_from_device)
        is_in = (pkt.ep_addr == 0x81) and pkt.is_from_device
        if not (is_out or is_in):
            continue
        if len(pkt.payload) == 0:
            continue

        direction = "OUT 0x01" if is_out else "IN  0x81"
        buf = pkt.payload
        rpt_id = buf[0]

        if len(buf) != 64:
            divergences.append(
                f"Frame #{pkt.frame_no} ({direction}): packet length is {len(buf)} bytes (expected 64)."
            )

        if rpt_id not in KNOWN_REPORT_IDS:
            if rpt_id in HFD_DIAGNOSTIC_REPORT_IDS:
                notes.append(
                    f"Frame #{pkt.frame_no} ({direction}): HFD DSP/EEPROM inspection report "
                    f"0x{rpt_id:02X} ({buf[:8].hex(' ')})."
                )
            else:
                unexpected_report_ids.add(rpt_id)
                divergences.append(
                    f"Frame #{pkt.frame_no} ({direction}): unexpected Report ID 0x{rpt_id:02X} "
                    f"(first 8 bytes: {buf[:8].hex(' ')})."
                )

        ev: Dict[str, Any] = {
            "frame": pkt.frame_no,
            "time_s": round(pkt.timestamp_s, 6),
            "direction": direction.strip(),
            "length": len(buf),
            "report_id": f"0x{rpt_id:02X}",
            "hex_head_32": buf[:32].hex(" "),
            "hex_tail_32": buf[32:64].hex(" "),
        }

        if is_in and rpt_id == 0x05 and len(buf) == 64:
            amp_ch = (
                device_capabilities.get("channels", 0)
                if device_capabilities is not None
                else 0
            )
            decoded = decode_state_0x05(buf, amp_channels=amp_ch)
            ev["decoded"] = decoded
            if prev_in_0x05 is not None:
                for idx in range(32, 64):
                    if buf[idx] != prev_in_0x05[idx]:
                        dynamic_tail_bytes_in_0x05.add(idx)
            prev_in_0x05 = buf
            last_in_0x05 = buf
            last_in_0x05_frame = pkt.frame_no
            shadow_settings = bytearray(buf[:SETTINGS_PAYLOAD_LEN])
            sanitize_shadow_settings(shadow_settings)

        elif is_in and rpt_id == 0x06 and len(buf) >= 16:
            parsed_cap = decode_device_info_0x06(buf)
            if parsed_cap is not None:
                device_capabilities = parsed_cap
                ev["capabilities"] = device_capabilities
            else:
                ev["capabilities_ignored"] = "pre-probe (product_id=0x00)"

        elif is_in and rpt_id == 0x66 and len(buf) >= 13:
            code_idx = buf[11] & 0x1F
            if code_idx == 0x1F:
                code_idx = 0
            cap_pid = (
                device_capabilities.get("product_id_int", 0)
                if device_capabilities is not None
                else 0
            )
            eff_product_id = cap_pid if cap_pid else buf[12]
            code_table = (
                DSP3_224_PRODUCT_CODES
                if 0x20 <= eff_product_id <= 0x22
                else DSP3_213_PRODUCT_CODES
            )
            pcode = code_table[code_idx] if code_idx < len(code_table) else "Unknown"
            ev["product_code"] = pcode
            if device_capabilities is not None:
                device_capabilities["product_code"] = pcode

        elif is_out and rpt_id == 0x65 and len(buf) >= 4:
            last_out_0x65_addr = (buf[3] << 8) | buf[2]

        elif is_in and rpt_id == 0x65 and last_out_0x65_addr == 0x0120:
            raw_m = buf[2:].split(b"\x00", 1)[0]
            if raw_m and all(0x20 <= b <= 0x7E for b in raw_m):
                eeprom_model_name = raw_m.decode("ascii", errors="replace")
                ev["model_name"] = eeprom_model_name

        elif is_in and rpt_id == 0x03:
            ev["filter_name"] = decode_filter_name_0x03(buf)
            ev["subcmd"] = f"0x{buf[1]:02X}" if len(buf) > 1 else ""

        elif is_out and rpt_id == 0x06:
            ev["request"] = f"GET_INFO/STATE (0x{buf[0]:02X} 0x{buf[1]:02X})"
            if len(buf) >= 2 and buf[1] not in (0x01, 0x02, 0x03, 0x04):
                divergences.append(
                    f"Frame #{pkt.frame_no} (OUT 0x01): unknown report 0x06 subcmd 0x{buf[1]:02X}."
                )
            elif len(buf) >= 2 and buf[1] not in (0x01, 0x02, 0x03):
                notes.append(
                    f"Frame #{pkt.frame_no} (OUT 0x01): HFD metadata query 0x06 0x{buf[1]:02X} "
                    f"(usb_driver.c uses 0x06 0x01..0x03 for capabilities/state/productcode)."
                )
            if any(b != 0 for b in buf[2:]):
                notes.append(
                    f"Frame #{pkt.frame_no} (OUT 0x06): non-zero bytes in [2..63]: {buf[2:].hex(' ')}"
                )

        elif is_out and rpt_id == 0x03:
            ev["request"] = f"FILTER_CMD (0x{buf[0]:02X} 0x{buf[1]:02X})"
            if len(buf) >= 2 and buf[1] != 0x08:
                notes.append(
                    f"Frame #{pkt.frame_no} (OUT 0x03): subcmd 0x{buf[1]:02X} (usb_driver.c uses 0x08 for filter name)."
                )

        elif is_out and rpt_id == 0x05 and len(buf) == 64:
            amp_ch = (
                device_capabilities.get("channels", 0)
                if device_capabilities is not None
                else 0
            )
            decoded_out = decode_state_0x05(buf, amp_channels=amp_ch)
            ev["decoded"] = decoded_out

            # Check 1: Are telemetry tail bytes [44..63] all 0x00 as in HFD & usb_driver.c?
            non_zero_tail = [
                (i, f"0x{buf[i]:02X}")
                for i in range(SETTINGS_PAYLOAD_LEN, 64)
                if buf[i] != 0x00
            ]
            if non_zero_tail:
                divergences.append(
                    f"Frame #{pkt.frame_no} (OUT 0x05): non-zero bytes in [{SETTINGS_PAYLOAD_LEN}..63] "
                    f"(expected all 0x00): {non_zero_tail}"
                )

            # Check 2: Are bytes [1, 5, 23, 26, 32, 33, 34] zeroed as in HFD & usb_driver.c?
            non_zero_reserved = [
                (i, f"0x{buf[i]:02X}")
                for i in EXPECTED_ZEROED_OUT_INDICES
                if buf[i] != 0x00
            ]
            if non_zero_reserved:
                divergences.append(
                    f"Frame #{pkt.frame_no} (OUT 0x05): non-zero value in expected-zeroed "
                    f"indices {list(EXPECTED_ZEROED_OUT_INDICES)}: {non_zero_reserved}"
                )

            # Check 3: Byte-by-byte diff against most recent IN 0x81 0x05 state report
            diff_record: Dict[str, Any] = {
                "out_frame": pkt.frame_no,
                "out_time_s": round(pkt.timestamp_s, 6),
                "baseline_in_frame": last_in_0x05_frame,
                "decoded_out": decoded_out,
                "non_zero_tail_44_63": non_zero_tail,
                "non_zero_in_reserved": non_zero_reserved,
                "changed_0_43": [],
                "zeroed_from_in_0_43": [],
                "unexpected_diff_0_43": [],
            }

            if last_in_0x05 is None:
                notes.append(
                    f"Frame #{pkt.frame_no}: OUT 0x05 sent before any IN 0x05 baseline was captured."
                )
            else:
                in_dec = decode_state_0x05(last_in_0x05, amp_channels=amp_ch)
                diff_record["baseline_decoded_in"] = in_dec

                # Check preset switch volume preservation
                if decoded_out["preset"] != in_dec["preset"]:
                    if decoded_out["volume_centi_db"] != in_dec["volume_centi_db"]:
                        notes.append(
                            f"Frame #{pkt.frame_no}: Preset switch {in_dec['preset']} -> {decoded_out['preset']} "
                            f"also changed volume {in_dec['volume_db']:.2f} dB -> {decoded_out['volume_db']:.2f} dB."
                        )
                    else:
                        notes.append(
                            f"Frame #{pkt.frame_no}: Preset switch {in_dec['preset']} -> {decoded_out['preset']} "
                            f"preserved volume at {decoded_out['volume_db']:.2f} dB (matches Decision #1)."
                        )

                known_control_indices = {
                    0, 1, 2, 3, 4, 5, 6, 11, 12, 13, 14, 23, 26, 27, 28, 29, 30, 31,
                    32, 33, 34, 36, 37, 38, 39, 40, 41, 42, 43,
                }
                for idx in range(SETTINGS_PAYLOAD_LEN):
                    in_b = last_in_0x05[idx]
                    out_b = buf[idx]
                    if in_b != out_b:
                        change = {
                            "byte": idx,
                            "in": f"0x{in_b:02X}",
                            "out": f"0x{out_b:02X}",
                        }
                        diff_record["changed_0_43"].append(change)
                        if out_b == 0x00 and idx in EXPECTED_ZEROED_OUT_INDICES:
                            diff_record["zeroed_from_in_0_43"].append(change)
                        elif idx not in known_control_indices:
                            diff_record["unexpected_diff_0_43"].append(change)
                            divergences.append(
                                f"Frame #{pkt.frame_no} (OUT 0x05): byte[{idx}] changed "
                                f"0x{in_b:02X} -> 0x{out_b:02X} outside known control/zeroed fields!"
                            )

                # Check byte 6: hypex_codec.c masks to 0x87 (bits 0..2 preserved, bit 7 mute)
                if (last_in_0x05[6] & 0x07) != (buf[6] & 0x07):
                    divergences.append(
                        f"Frame #{pkt.frame_no} (OUT 0x05): byte[6] lower bits [0..2] changed "
                        f"0x{last_in_0x05[6] & 0x07:02X} -> 0x{buf[6] & 0x07:02X} "
                        f"(usb_driver.c only toggles bit 7 for mute and masks byte[6] with 0x87)."
                    )
                if (buf[6] & 0x78) != 0:
                    divergences.append(
                        f"Frame #{pkt.frame_no} (OUT 0x05): byte[6] masked bits [3..6] non-zero "
                        f"0x{buf[6] & 0x78:02X} (hypex_codec.c masks byte[6] with 0x87)."
                    )

                # Check bytes 11 and 27: hypex_codec.c masks to low nibble (& 0x0F)
                for masked_idx, field_label in (
                    (11, "system option flags"),
                    (27, "digital channel select"),
                ):
                    if (last_in_0x05[masked_idx] & 0x0F) != (buf[masked_idx] & 0x0F):
                        divergences.append(
                            f"Frame #{pkt.frame_no} (OUT 0x05): byte[{masked_idx}] ({field_label}) "
                            f"low nibble [0..3] changed 0x{last_in_0x05[masked_idx] & 0x0F:02X} -> "
                            f"0x{buf[masked_idx] & 0x0F:02X}."
                        )
                    if (buf[masked_idx] & 0xF0) != 0:
                        divergences.append(
                            f"Frame #{pkt.frame_no} (OUT 0x05): byte[{masked_idx}] ({field_label}) "
                            f"upper nibble [4..7] non-zero 0x{buf[masked_idx] & 0xF0:02X} "
                            f"(hypex_codec.c masks byte[{masked_idx}] with 0x0F)."
                        )

                # Check if bytes 12..14 upper bits [5..7] changed
                for p_idx in range(3):
                    b_i = 12 + p_idx
                    if (last_in_0x05[b_i] & 0xE0) != (buf[b_i] & 0xE0):
                        divergences.append(
                            f"Frame #{pkt.frame_no} (OUT 0x05): byte[{b_i}] (Preset {p_idx + 1}) "
                            f"upper bits [5..7] changed 0x{last_in_0x05[b_i] & 0xE0:02X} -> "
                            f"0x{buf[b_i] & 0xE0:02X}."
                        )

                # Check source validity against detected IN 0x06 capability mask
                if device_capabilities is not None:
                    cap_mask = device_capabilities["supported_sources_mask_int"]
                    for p_cfg in decoded_out["preset_configs"]:
                        sid = p_cfg["source_id"]
                        if (cap_mask & (1 << sid)) == 0:
                            divergences.append(
                                f"Frame #{pkt.frame_no} (OUT 0x05): Preset {p_cfg['preset']} source "
                                f"{p_cfg['source']} ({sid}) not in IN 0x06 supported mask 0x{cap_mask:02X}!"
                            )

                # Exact 64/64-byte usb_driver.c replay check
                if shadow_settings is not None:
                    sim = bytearray(64)
                    sim[:SETTINGS_PAYLOAD_LEN] = shadow_settings
                    sanitize_shadow_settings(sim)

                    sim_actions: List[str] = []
                    if buf[2] != sim[2]:
                        sim_actions.append(f"SET_PRESET({buf[2]})")
                        sim[2] = buf[2]
                    if buf[3:5] != sim[3:5]:
                        vol_c = struct.unpack_from("<h", buf, 3)[0]
                        sim_actions.append(f"SET_VOLUME({vol_c})")
                        sim[3:5] = buf[3:5]
                        sim[6] &= 0x7F
                    if (buf[6] & 0x80) != (sim[6] & 0x80):
                        mute_v = 1 if (buf[6] & 0x80) else 0
                        sim_actions.append(f"SET_MUTE({mute_v})")
                        sim[6] = (sim[6] & 0x7F) | (0x80 if mute_v else 0x00)
                    ch_limit = fir_channel_limit_mask(amp_ch)
                    for p_idx in range(3):
                        b_i = 12 + p_idx
                        if (buf[b_i] & 0x0F) != (sim[b_i] & 0x0F):
                            src_v = buf[b_i] & 0x0F
                            sim_actions.append(
                                f"SET_SOURCE_P{p_idx + 1}({decode_source(src_v)})"
                            )
                            sim[b_i] = (sim[b_i] & 0xF0) | src_v
                        if (buf[b_i] & 0x10) != (sim[b_i] & 0x10):
                            eq_v = 1 if (buf[b_i] & 0x10) else 0
                            sim_actions.append(f"SET_EQ_P{p_idx + 1}({eq_v})")
                            sim[b_i] = (
                                (sim[b_i] | 0x10) if eq_v else (sim[b_i] & ~0x10)
                            )
                        fir_i = 28 + p_idx
                        is_out_fir = bool(sim[31] & (1 << p_idx))
                        if is_out_fir:
                            if (buf[fir_i] & 0x07) != (sim[fir_i] & 0x07):
                                fir_v = 1 if (buf[fir_i] & 0x07) else 0
                                sim_actions.append(f"SET_FIR_P{p_idx + 1}({fir_v})")
                                ld_ch = (sim[fir_i] >> 4) & ch_limit
                                if fir_v:
                                    if ld_ch:
                                        sim[fir_i] = (sim[fir_i] & ~0x07) | ld_ch
                                else:
                                    sim[fir_i] = sim[fir_i] & ~0x07
                        else:
                            if (buf[fir_i] & 0x08) != (sim[fir_i] & 0x08):
                                fir_v = 1 if (buf[fir_i] & 0x08) else 0
                                sim_actions.append(f"SET_FIR_P{p_idx + 1}({fir_v})")
                                sim[fir_i] = (
                                    (sim[fir_i] | 0x08)
                                    if (fir_v and (sim[fir_i] & 0x80))
                                    else (sim[fir_i] & ~0x08)
                                )
                    sanitize_shadow_settings(sim)

                    replay_ok = bytes(sim) == buf
                    diff_record["replay_actions"] = sim_actions
                    diff_record["replay_64_of_64_exact"] = replay_ok
                    if replay_ok:
                        replay_exact_matches += 1
                    else:
                        mismatch_bytes = [
                            (i, f"sim=0x{sim[i]:02X}", f"hfd=0x{buf[i]:02X}")
                            for i in range(64)
                            if sim[i] != buf[i]
                        ]
                        diff_record["replay_mismatches"] = mismatch_bytes
                        divergences.append(
                            f"Frame #{pkt.frame_no} (OUT 0x05): 64-byte usb_driver.c replay mismatch: "
                            f"{mismatch_bytes}"
                        )

                    # Mirror commit_shadow_settings() in usb_driver.c
                    shadow_settings = bytearray(sim[:SETTINGS_PAYLOAD_LEN])
                    sanitize_shadow_settings(shadow_settings)

            out_0x05_diffs.append(diff_record)

        timeline.append(ev)

    return {
        "target_bus": bus,
        "target_device_address": dev_addr,
        "descriptors": desc.__dict__ if desc else None,
        "eeprom_model_name": eeprom_model_name,
        "device_capabilities": device_capabilities,
        "total_hypex_events": len(timeline),
        "out_0x05_count": len(out_0x05_diffs),
        "replay_exact_matches": replay_exact_matches,
        "dynamic_in_0x05_tail_bytes": sorted(dynamic_tail_bytes_in_0x05),
        "unexpected_report_ids": [f"0x{x:02X}" for x in sorted(unexpected_report_ids)],
        "divergences": divergences,
        "notes": notes,
        "out_0x05_diffs": out_0x05_diffs,
        "timeline": timeline,
    }


# ============================================================================
# 4. Human-Readable Report Printer & CLI
# ============================================================================


def print_report(path: str, total_pkts: int, report: Dict[str, Any], verbose: bool) -> None:
    print("=" * 78)
    print(f"HYPEX FUSIONAMP USB PROTOCOL AUDIT: {os.path.basename(path)}")
    print("=" * 78)
    print(f"Total USBPcap packets in file : {total_pkts}")
    print(
        f"Target Hypex USB device       : Bus {report['target_bus']}, "
        f"Device Address {report['target_device_address']}"
    )

    desc = report.get("descriptors")
    print("\n--- 1. USB Descriptors & VBUS Power Draw ---")
    if not desc or desc.get("vid") is None:
        print("  (No USB Device/Configuration descriptors present in this capture.)")
        print("  Tip: Ensure USBPcap '--inject-descriptors' is enabled when starting capture.")
    else:
        bcd_usb = desc.get("bcd_usb") or 0
        bcd_dev = desc.get("bcd_device") or 0
        print(
            f"  VID:PID           : 0x{desc['vid']:04X}:0x{desc['pid']:04X} "
            f"(bcdUSB=0x{bcd_usb:04X}, bcdDevice=0x{bcd_dev:04X}, EP0 MPS={desc.get('max_packet_size0')})"
        )
        if desc.get("strings"):
            print(f"  Strings           : {', '.join(repr(s) for s in desc['strings'])}")
        if desc.get("b_max_power_ma") is not None:
            print(
                f"  Configuration     : bConfigurationValue={desc['config_value']}, "
                f"bmAttributes=0x{desc['bm_attributes']:02X} "
                f"(Self-Powered={desc['self_powered']}, Remote-Wakeup={desc['remote_wakeup']})"
            )
            print(
                f"  VBUS bMaxPower    : {desc['b_max_power_ma']} mA "
                f"(raw=0x{desc['b_max_power_raw']:02X})"
            )
        for iface in desc.get("interfaces", []):
            print(
                f"  Interface         : #{iface['bInterfaceNumber']} alt {iface['bAlternateSetting']} "
                f"(Class=0x{iface['bInterfaceClass']:02X}, SubClass=0x{iface['bInterfaceSubClass']:02X}, "
                f"Proto=0x{iface['bInterfaceProtocol']:02X}, EPs={iface['bNumEndpoints']})"
            )
        for hid in desc.get("hid_descriptors", []):
            print(
                f"  HID Descriptor    : bcdHID={hid['bcdHID']}, "
                f"ReportDescLen={hid['wDescriptorLength']} bytes"
            )
        for ep in desc.get("endpoints", []):
            print(
                f"  Endpoint          : {ep['bEndpointAddress']} ({ep['direction']:<3} {ep['transferType']:<9}) "
                f"wMaxPacketSize={ep['wMaxPacketSize']} B, bInterval={ep['bInterval']} ms"
            )
    if report.get("eeprom_model_name"):
        print(f"  EEPROM Model      : {report['eeprom_model_name']} (via 0x65 @ 0x0120)")
    cap = report.get("device_capabilities")
    if cap:
        bundle_s = f" (bundle {cap['bundle_version']})" if cap.get("bundle_version") else ""
        pcode_s = f", productcode={cap['product_code']}" if cap.get("product_code") else ""
        print(
            f"  Capabilities 0x06 : product={cap['product_id']}{pcode_s}, {cap['channels']}-ch, "
            f"fw {cap['fw_version']}{bundle_s}, fir_capable={cap['fir_capable']}, "
            f"mask={cap['supported_sources_mask']} ({', '.join(cap['supported_sources'])})"
        )

    print(f"\n--- 2. Chronological Hypex Transfers ({report['total_hypex_events']} events) ---")
    if not report["timeline"]:
        print("  (No Interrupt OUT 0x01 / IN 0x81 or Class Control transfers found.)")
    for ev in report["timeline"]:
        if ev.get("dir") == "CTRL_SETUP":
            print(
                f"  [#{ev['frame']:>5} @{ev['time_s']:>8.4f}s] CTRL SETUP "
                f"bmReq={ev['bmRequestType']} bReq={ev['bRequest']} "
                f"wVal={ev['wValue']} wIdx={ev['wIndex']} wLen={ev['wLength']}"
            )
            continue

        hdr = (
            f"  [#{ev['frame']:>5} @{ev['time_s']:>8.4f}s] {ev['direction']} "
            f"len={ev['length']:>2} id={ev['report_id']}"
        )
        if "decoded" in ev:
            d = ev["decoded"]
            p_summary = " ".join(
                f"P{p['preset']}:{p['source']}"
                f"{'+EQ' if p['eq_on'] else ''}"
                f"{'+FIR' if p['fir_on'] else ('+FIR(off)' if p['fir_loaded'] else '')}"
                for p in d["preset_configs"]
            )
            print(
                f"{hdr} | Preset={d['preset']} Vol={d['volume_db']:+6.2f}dB "
                f"Mute={int(d['is_muted'])} CurSrc={d['current_source']} [{p_summary}]"
            )
        elif "filter_name" in ev:
            print(f"{hdr} | sub={ev['subcmd']} FilterName={ev['filter_name']!r}")
        elif "request" in ev:
            print(f"{hdr} | {ev['request']}")
        else:
            print(f"{hdr} | head={ev['hex_head_32']}")

        if verbose:
            print(f"      [00..31] {ev['hex_head_32']}")
            print(f"      [32..63] {ev['hex_tail_32']}")

    print(f"\n--- 3. OUT 0x01 Report 0x05 Byte-Level Diffs ({report['out_0x05_count']} writes) ---")
    if not report["out_0x05_diffs"]:
        print("  (No OUT 0x01 Report 0x05 settings writes captured.)")
    for d in report["out_0x05_diffs"]:
        base = f"IN #{d['baseline_in_frame']}" if d["baseline_in_frame"] else "NONE"
        print(f"  * OUT #{d['out_frame']} (@{d['out_time_s']:.4f}s) vs baseline {base}:")
        if d["changed_0_43"]:
            changes_str = ", ".join(
                f"b[{c['byte']}]: {c['in']}->{c['out']}" for c in d["changed_0_43"]
            )
            print(f"      Changed in [0..43]     : {changes_str}")
        else:
            print("      Changed in [0..43]     : (identical to baseline IN 0x05)")
        print(
            f"      Non-zero [44..63]      : {d['non_zero_tail_44_63'] if d['non_zero_tail_44_63'] else 'None (all 0x00 - matches HFD & usb_driver.c)'}"
        )
        print(
            f"      Non-zero reserved mask : {d['non_zero_in_reserved'] if d['non_zero_in_reserved'] else 'None (all 0x00 - matches HFD & usb_driver.c)'}"
        )
        if "replay_64_of_64_exact" in d:
            act_s = " + ".join(d.get("replay_actions") or ["NOOP"])
            r_s = "64/64 EXACT MATCH" if d["replay_64_of_64_exact"] else "MISMATCH"
            print(f"      usb_driver.c replay    : {act_s} -> {r_s}")

    if report["out_0x05_count"] > 0:
        print(
            f"\n  Replay Verification Summary: {report['replay_exact_matches']}/{report['out_0x05_count']} "
            f"OUT 0x05 packets matched 64/64 bytes bit-for-bit."
        )

    if report["dynamic_in_0x05_tail_bytes"]:
        print(
            f"\n  Observed changing IN 0x05 bytes in [32..63]: {report['dynamic_in_0x05_tail_bytes']}"
        )

    print("\n--- 4. Protocol Divergence & Audit Summary vs main/usb_driver.c ---")
    if report["notes"]:
        print("  Notes:")
        for n in report["notes"]:
            print(f"    - {n}")
    if report["divergences"]:
        print(f"  [!] DIVERGENCES DETECTED ({len(report['divergences'])}):")
        for div in report["divergences"]:
            print(f"    * {div}")
    else:
        print("  [OK] Zero divergences from main/usb_driver.c detected.")
    print("=" * 78)


def run_tshark_summary(pcap_path: str) -> None:
    tshark = shutil.which("tshark") or r"C:\Program Files\Wireshark\tshark.exe"
    if not os.path.isfile(tshark):
        print("tshark executable not found; skipping --use-tshark cross-check.", file=sys.stderr)
        return
    cmd = [
        tshark,
        "-r",
        pcap_path,
        "-T",
        "fields",
        "-e",
        "frame.number",
        "-e",
        "usb.bus_id",
        "-e",
        "usb.device_address",
        "-e",
        "usb.endpoint_address",
        "-e",
        "usb.data_len",
        "-e",
        "usb.idVendor",
        "-e",
        "usb.idProduct",
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    print("\n--- tshark Cross-Check (frame / bus / addr / ep / len / vid / pid) ---")
    for line in res.stdout.splitlines()[:40]:
        print("  " + line)


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Audit Hypex FusionAmp USBPcap (.pcap/.pcapng) captures against main/usb_driver.c."
    )
    parser.add_argument("pcap", help="Path to .pcap or .pcapng capture file")
    parser.add_argument(
        "--device-addr",
        type=int,
        default=None,
        help="Override USB device address (auto-detected via VID 0x345E PID 0x03E8 by default)",
    )
    parser.add_argument(
        "--bus",
        type=int,
        default=None,
        help="Optional USBPcap Root Hub bus number filter",
    )
    parser.add_argument(
        "--vid",
        type=lambda s: int(s, 0),
        default=HYPEX_VID,
        help="Target USB Vendor ID (default: 0x345E)",
    )
    parser.add_argument(
        "--pid",
        type=lambda s: int(s, 0),
        default=HYPEX_PID,
        help="Target USB Product ID (default: 0x03E8)",
    )
    parser.add_argument(
        "-v", "--verbose", action="store_true", help="Print full 64-byte hex dumps per packet"
    )
    parser.add_argument(
        "--json", dest="json_out", default=None, help="Write structured audit report to JSON file"
    )
    parser.add_argument(
        "--use-tshark",
        action="store_true",
        help="Also print a tshark field summary for cross-verification",
    )
    parser.add_argument(
        "--fail-on-divergence",
        action="store_true",
        help="Exit with code 1 if any protocol divergences are detected",
    )
    args = parser.parse_args(argv)

    if not os.path.isfile(args.pcap):
        print(f"Error: capture file not found: {args.pcap}", file=sys.stderr)
        return 2

    try:
        packets = load_capture(args.pcap)
    except (OSError, ValueError) as exc:
        print(f"Error: failed to load capture {args.pcap}: {exc}", file=sys.stderr)
        return 2
    descriptors = extract_all_descriptors(packets)
    target = select_hypex_device(
        packets, descriptors, args.device_addr, args.bus, args.vid, args.pid
    )

    if target is None:
        print(
            f"No Hypex USB device (VID=0x{args.vid:04X} PID=0x{args.pid:04X}) found in {args.pcap}.",
            file=sys.stderr,
        )
        if descriptors:
            print("Discovered USB devices in capture:", file=sys.stderr)
            for (b, a), d in sorted(descriptors.items()):
                v_str = f"0x{d.vid:04X}" if d.vid is not None else "????"
                p_str = f"0x{d.pid:04X}" if d.pid is not None else "????"
                print(f"  Bus {b} Addr {a}: VID={v_str} PID={p_str} Strings={d.strings}", file=sys.stderr)
        return 1

    report = audit_hypex_traffic(packets, target, descriptors.get(target))
    print_report(args.pcap, len(packets), report, verbose=args.verbose)

    if args.use_tshark:
        run_tshark_summary(args.pcap)

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
        print(f"Wrote JSON audit report to {args.json_out}")

    if args.fail_on_divergence and report["divergences"]:
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
