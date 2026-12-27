#!/usr/bin/env python3
"""Unpack flat gcov.bin (dumped on Vita by gcov_vita.c) into per-TU .gcda files.

Format: repeated [u32_le filename_len][filename bytes][u32_le data_len][gcda bytes]
Default output dir: <melee>/build/pgo/gcc  (mounted in Docker as /profile/gcc).
"""
import argparse
import os
import struct
from pathlib import Path


def _scan_max_counter(payload: bytes) -> int:
    """Scan GCOV_TAG_COUNTER_BASE (0x01a10000) records in a GCC 12+ .gcda file (byte-length records) for max u64 counter."""
    # GCC 12+ .gcda header: magic(4), version(4), stamp(4), checksum(4) = 16 bytes
    if len(payload) < 16 or payload[:4] != b"adcg":
        return 0
    off = 16
    n = len(payload)
    best = 0
    while off + 8 <= n:
        tag, length = struct.unpack_from("<Ii", payload, off)
        off += 8
        if length < 0:
            # GCC 12+ all-zero counter shorthand: negative byte count means 0 payload bytes follow.
            continue
        if off + length > n:
            break
        if tag == 0x01A10000 and length >= 8 and (length % 8) == 0:
            for i in range(0, length, 8):
                (v,) = struct.unpack_from("<Q", payload, off + i)
                if v > best:
                    best = v
        off += length
    return best


def _ensure_object_summary(payload: bytes, global_sum_max: int) -> bytes:
    """Insert GCOV_TAG_OBJECT_SUMMARY (0xA1000000, len=8 bytes: runs=1, sum_max) after 16-byte header if missing.

    Without OBJECT_SUMMARY (__gcov_info_to_gcda does not emit one), GCC silently drops every function profile
    and emits zero .text.hot.* sections while still enabling -funroll-loops.
    """
    if len(payload) < 16 or payload[:4] != b"adcg":
        return payload
    if len(payload) >= 24:
        (first_tag,) = struct.unpack_from("<I", payload, 16)
        if first_tag == 0xA1000000:
            return payload
    sum_max = min(max(global_sum_max, 1), 0xFFFFFFFF)
    summary = struct.pack("<IIII", 0xA1000000, 8, 1, sum_max)
    return payload[:16] + summary + payload[16:]


def unpack(src_path: Path, out_dir: Path, clean: bool = True) -> tuple[int, int]:
    data = src_path.read_bytes()
    if clean and out_dir.exists():
        for p in out_dir.rglob("*.gcda"):
            p.unlink()

    off = 0
    n = len(data)
    entries: list[tuple[Path, bytes]] = []
    global_max = 0
    while off < n:
        if off + 4 > n:
            raise ValueError(f"truncated filename_len at offset {off}")
        (fn_len,) = struct.unpack_from("<I", data, off)
        off += 4
        if off + fn_len + 4 > n:
            raise ValueError(f"truncated filename/data_len at offset {off}")
        fn = data[off : off + fn_len].decode("utf-8", errors="strict")
        off += fn_len
        (gcda_len,) = struct.unpack_from("<I", data, off)
        off += 4
        if off + gcda_len > n:
            raise ValueError(f"truncated gcda payload ({gcda_len} bytes) at offset {off}")
        payload = data[off : off + gcda_len]
        off += gcda_len

        rel = fn.lstrip("/")
        norm = Path(os.path.normpath(rel))
        if norm.is_absolute() or ".." in norm.parts:
            raise ValueError(f"unsafe path in gcov.bin: {fn!r}")
        m = _scan_max_counter(payload)
        if m > global_max:
            global_max = m
        entries.append((norm, payload))

    count = 0
    total_gcda = 0
    for norm, payload in entries:
        fixed = _ensure_object_summary(payload, global_max)
        dst = out_dir / norm
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(fixed)
        count += 1
        total_gcda += len(fixed)
    print(f"Injected OBJECT_SUMMARY (runs=1, sum_max={global_max}) across {count} .gcda files")
    return count, total_gcda


def main() -> None:
    default_out = Path(__file__).resolve().parent.parent / "pgo" / "gcc"
    ap = argparse.ArgumentParser(description="Unpack Vita gcov.bin into .gcda tree")
    ap.add_argument("gcov_bin", type=Path, help="Path to gcov.bin pulled from ux0:data/melee-hd/gcov.bin")
    ap.add_argument("out_dir", nargs="?", type=Path, default=default_out, help=f"Output root (default: {default_out})")
    ap.add_argument("--no-clean", action="store_true", help="Do not delete existing *.gcda under out_dir first")
    args = ap.parse_args()
    count, total_gcda = unpack(args.gcov_bin, args.out_dir, clean=not args.no_clean)
    print(f"Unpacked {count} .gcda files ({total_gcda} bytes) into {args.out_dir}")


if __name__ == "__main__":
    main()
