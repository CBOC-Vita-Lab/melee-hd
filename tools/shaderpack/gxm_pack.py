#!/usr/bin/env python3
# SPDX-License-Identifier: Unlicense
"""Melee HD 1.2 GXM shader pack / cache tool ('MLHG' .gxc / .pack + 'MHSHTXT1' .mhs).

Matches the exact binary layout of Melee HD 1.2's direct-GXM gxm_shader.cpp
(and optionally MP4's 'MP5G' packs via --magic MP5G):
  FileHeader  : <IIII  magic='MLHG'(0x47484C4D), version, count, abi
  EntryHeader : <QII   hash (XXH64), size, flags (0 or XXH32|1 checksum)
  Payload     : `size` bytes of GXP binary + 0-padding to 16-byte boundary

Subcommands:
  gxm_pack.py merge OUT.pack IN1.gxc [IN2.gxc ...] [--magic MLHG|MP5G|HEX]
      Dedupe by hash (later inputs win), enforce matching (version, abi),
      drop torn tail entries (unless --strict), write deterministic sorted pack.
  gxm_pack.py inspect FILE [--entries] [--no-gxp-check] [--magic ...]
      Print header, ABI, entry/stage breakdown, checksum and torn-tail status.
  gxm_pack.py verify FILE [--expected-version V] [--expected-abi HEX]
                          [--allow-zero-count] [--no-gxp-check] [--magic ...]
                          [--texts DUMP.mhs ...] [--require-complete]
      Full integrity check: magic, ABI, header count, no torn tail, no dupes,
      zero padding, XXH32 entry checksums, GXP binary header/param/register
      validation, and coverage + stage-match check against MHSHTXT1 dumps.
  gxm_pack.py prune-torn IN.gxc [OUT.gxc | --in-place] [--force]
                         [--strip-checksums] [--magic ...]
      Recover valid entries before a torn or checksum-corrupted tail in a
      console card cache (.gxc) and rewrite a clean file with accurate count.
  gxm_pack.py from-mhs IN1.mhs [IN2.mhs ...] -o OUT.mhs
                       [--existing-pack PACK.gxc] [--cache-version V]
                       [--profile-word HEX] [--gen N] [--manifest PATH]
                       [--magic ...]
      Convert Melee's harvested shaderlist.mhs (MHSHTXT1) into a deduplicated,
      pair-stripped dump ready for on-Vita GXM ShaderPrecompileDump, optionally
      subtracting shaders already present in an existing GXM pack.
  gxm_pack.py abi [--translator N] [--gen N] [--cache N] ...
      Compute the exact AbiString and 32-bit AbiWord used in pack headers.
"""

from __future__ import annotations

import argparse
import dataclasses
import os
import struct
import sys
import tempfile
from typing import Dict, List, Optional, Sequence, Tuple

# ---------------------------------------------------------------------------
# Binary format constants (bit-exact with gxm_internal.h / gxm_shader.cpp)
# ---------------------------------------------------------------------------
MAGIC_MLHG = 0x47484C4D  # "MLHG" little-endian (Melee HD 1.2 default)
MAGIC_MP5G = 0x4735504D  # "MP5G" little-endian (MP4 legacy compatibility)
MAGIC = MAGIC_MLHG

DEFAULT_CACHE_VERSION = 2
HDR_STRUCT = struct.Struct("<IIII")  # magic, version, count, abi (reserved)
ENT_STRUCT = struct.Struct("<QII")   # hash, size, flags

ENTRY_SUM_SEED = 0x53484452          # "SHDR"
ABI_SEED = 0x41424921                # "ABI!"
SHADER_HASH_SEED_BASE = 0x4D503547   # "MP5G"
MAX_FILE_OFFSET = 0x7FFFFFFF

# SceGxm parameter limits (matching gxm_shader.cpp)
GXP_HEADER_SIZE = 0x68
GXP_MAX_ATTR_REGISTER = 64
GXP_DEFAULT_UNIFORM_CONTAINER = 14
GXP_MAX_SAMPLER_UNITS = 16

MHS_MAGIC = b"MHSHTXT1"
MHS_HDR_STRUCT = struct.Struct("<8sQII")  # magic, profile_word, gen, reserved
MHS_REC_STRUCT = struct.Struct("<II")     # kind (1=VS, 2=FS, 3=pair), length
GLSL_VERSION_PREFIX = b"#version 100\n"

# ---------------------------------------------------------------------------
# Pure-Python XXH32 & XXH64 (bit-exact with vgx/vgx/third_party/xxhash.h)
# ---------------------------------------------------------------------------
_M32 = 0xFFFFFFFF
_P32_1 = 0x9E3779B1
_P32_2 = 0x85EBCA77
_P32_3 = 0xC2B2AE3D
_P32_4 = 0x27D4EB2F
_P32_5 = 0x165667B1

_M64 = 0xFFFFFFFFFFFFFFFF
_P64_1 = 0x9E3779B185EBCA87
_P64_2 = 0xC2B2AE3D27D4EB4F
_P64_3 = 0x165667B19E3779F9
_P64_4 = 0x85EBCA77C2B2AE63
_P64_5 = 0x27D4EB2F165667C5


def parse_magic(spec: str) -> int:
    """Parse pack magic from 'MLHG', 'MP5G', any 4-char ASCII tag, or hex."""
    s = spec.strip()
    upper = s.upper()
    if upper == "MLHG":
        return MAGIC_MLHG
    if upper == "MP5G":
        return MAGIC_MP5G
    if s.lower().startswith("0x"):
        val = int(s, 16)
        if not (0 <= val <= _M32):
            raise ValueError(f"magic out of 32-bit range: {spec!r}")
        return val
    if len(s) == 4 and all(32 <= ord(ch) < 127 for ch in s):
        return struct.unpack("<I", s.encode("ascii"))[0]
    try:
        val = int(s, 16)
    except ValueError as exc:
        raise ValueError(f"invalid magic {spec!r} (expected MLHG, MP5G, 4-char ASCII, or hex)") from exc
    if not (0 <= val <= _M32):
        raise ValueError(f"magic out of 32-bit range: {spec!r}")
    return val


def format_magic(magic: int) -> str:
    raw = struct.pack("<I", magic & _M32)
    if all(32 <= b < 127 for b in raw):
        return f"{raw.decode('ascii')} (0x{magic:08x})"
    return f"0x{magic:08x}"


def _rotl32(v: int, r: int) -> int:
    return ((v << r) | (v >> (32 - r))) & _M32


def _rotl64(v: int, r: int) -> int:
    return ((v << r) | (v >> (64 - r))) & _M64


def xxh32(data: bytes, seed: int = 0) -> int:
    seed &= _M32
    n = len(data)
    i = 0
    if n >= 16:
        v1 = (seed + _P32_1 + _P32_2) & _M32
        v2 = (seed + _P32_2) & _M32
        v3 = seed & _M32
        v4 = (seed - _P32_1) & _M32
        while i + 16 <= n:
            w1, w2, w3, w4 = struct.unpack_from("<4I", data, i)
            v1 = (_rotl32((v1 + w1 * _P32_2) & _M32, 13) * _P32_1) & _M32
            v2 = (_rotl32((v2 + w2 * _P32_2) & _M32, 13) * _P32_1) & _M32
            v3 = (_rotl32((v3 + w3 * _P32_2) & _M32, 13) * _P32_1) & _M32
            v4 = (_rotl32((v4 + w4 * _P32_2) & _M32, 13) * _P32_1) & _M32
            i += 16
        h = (_rotl32(v1, 1) + _rotl32(v2, 7) + _rotl32(v3, 12) + _rotl32(v4, 18)) & _M32
    else:
        h = (seed + _P32_5) & _M32

    h = (h + n) & _M32
    while i + 4 <= n:
        w = struct.unpack_from("<I", data, i)[0]
        h = (_rotl32((h + w * _P32_3) & _M32, 17) * _P32_4) & _M32
        i += 4
    while i < n:
        h = (_rotl32((h + data[i] * _P32_5) & _M32, 11) * _P32_1) & _M32
        i += 1

    h = ((h ^ (h >> 15)) * _P32_2) & _M32
    h = ((h ^ (h >> 13)) * _P32_3) & _M32
    return (h ^ (h >> 16)) & _M32


def xxh64(data: bytes, seed: int = 0) -> int:
    seed &= _M64
    n = len(data)
    i = 0

    def _round64(acc: int, val: int) -> int:
        acc = (acc + val * _P64_2) & _M64
        acc = _rotl64(acc, 31)
        return (acc * _P64_1) & _M64

    if n >= 32:
        v1 = (seed + _P64_1 + _P64_2) & _M64
        v2 = (seed + _P64_2) & _M64
        v3 = seed & _M64
        v4 = (seed - _P64_1) & _M64
        while i + 32 <= n:
            w1, w2, w3, w4 = struct.unpack_from("<4Q", data, i)
            v1 = _round64(v1, w1)
            v2 = _round64(v2, w2)
            v3 = _round64(v3, w3)
            v4 = _round64(v4, w4)
            i += 32
        h = (_rotl64(v1, 1) + _rotl64(v2, 7) + _rotl64(v3, 12) + _rotl64(v4, 18)) & _M64
        for v in (v1, v2, v3, v4):
            h = (((h ^ _round64(0, v)) * _P64_1) + _P64_4) & _M64
    else:
        h = (seed + _P64_5) & _M64

    h = (h + n) & _M64
    while i + 8 <= n:
        w = struct.unpack_from("<Q", data, i)[0]
        h = ((_rotl64(h ^ _round64(0, w), 27) * _P64_1) + _P64_4) & _M64
        i += 8
    if i + 4 <= n:
        w = struct.unpack_from("<I", data, i)[0]
        h = ((_rotl64(h ^ ((w * _P64_1) & _M64), 23) * _P64_2) + _P64_3) & _M64
        i += 4
    while i < n:
        h = (_rotl64(h ^ ((data[i] * _P64_5) & _M64), 11) * _P64_1) & _M64
        i += 1

    h = ((h ^ (h >> 33)) * _P64_2) & _M64
    h = ((h ^ (h >> 29)) * _P64_3) & _M64
    return (h ^ (h >> 32)) & _M64


def entry_sum(payload: bytes) -> int:
    """Bit-exact with gxm_shader.cpp::EntrySum()."""
    return (xxh32(payload, ENTRY_SUM_SEED) | 1) & _M32


def abi_string(
    translator: int = 3,
    gen: int = 3,
    cache: int = DEFAULT_CACHE_VERSION,
    opt: int = 3,       # SHARK_OPT_FAST
    fastmath: int = 1,  # SHARK_ENABLE
    vsprec: int = 0,    # SHARK_DISABLE
    fsprec: int = 1,    # SHARK_ENABLE
    vsint: int = 0,     # SHARK_DISABLE
    fsint: int = 1,     # SHARK_ENABLE
) -> str:
    """Bit-exact with gxm_shader.cpp::AbiString()."""
    return (
        f"translator={translator} gen={gen} cache={cache} opt={opt} "
        f"fastmath={fastmath} vsprec={vsprec} fsprec={fsprec} "
        f"vsint={vsint} fsint={fsint}"
    )


def abi_word(abi_str: str) -> int:
    """Bit-exact with gxm_shader.cpp::AbiWord()."""
    return ((xxh64(abi_str.encode("utf-8"), ABI_SEED) & _M32) | 1) & _M32


def shader_hash(fragment: bool, text: bytes, cache_version: int = DEFAULT_CACHE_VERSION) -> int:
    """Bit-exact with gxm_shader.cpp::ShaderHash()."""
    seed = SHADER_HASH_SEED_BASE + (1 if fragment else 0) + (cache_version << 8)
    return xxh64(text, seed)


def align16(n: int) -> int:
    return (n + 15) & ~15


def align4(n: int) -> int:
    return (n + 3) & ~3


def _read_bounded_file(path: str) -> bytes:
    st = os.stat(path)
    if st.st_size > MAX_FILE_OFFSET:
        raise ValueError(f"{path}: file size {st.st_size} exceeds 2 GiB limit ({MAX_FILE_OFFSET})")
    with open(path, "rb") as f:
        return f.read()


# ---------------------------------------------------------------------------
# GXP binary header & parameter validation (Vita3K / gxm_shader.cpp ABI)
# ---------------------------------------------------------------------------
@dataclasses.dataclass(frozen=True)
class GxpParam:
    name: str
    category: int
    ptype: int
    components: int
    container: int
    array_size: int
    resource_index: int


@dataclasses.dataclass(frozen=True)
class GxpInfo:
    size_field: int
    is_fragment: bool
    default_uniform_words: int
    params: Tuple[GxpParam, ...]


def parse_gxp(payload: bytes) -> GxpInfo:
    """Validate SceGxmProgram (GXP) header and parameter table bounds."""
    if len(payload) < GXP_HEADER_SIZE:
        raise ValueError(f"GXP too short ({len(payload)} < {GXP_HEADER_SIZE} bytes)")
    if payload[:4] != b"GXP\x00":
        raise ValueError(f"bad GXP magic {payload[:4]!r}")
    if payload[4] != 1:
        raise ValueError(f"unsupported GXP major version {payload[4]}")
    size_field = struct.unpack_from("<I", payload, 0x08)[0]
    if size_field < GXP_HEADER_SIZE or size_field > len(payload):
        raise ValueError(f"GXP size field {size_field} out of bounds (entry {len(payload)})")
    prog_type = struct.unpack_from("<I", payload, 0x14)[0]
    is_fragment = bool(prog_type & 1)
    param_count = struct.unpack_from("<I", payload, 0x24)[0]
    param_rel = struct.unpack_from("<I", payload, 0x28)[0]
    uniform_words = struct.unpack_from("<I", payload, 0x64)[0]

    params: List[GxpParam] = []
    if param_count > 0:
        base = 0x28 + param_rel
        table_end = base + 16 * param_count
        if base < GXP_HEADER_SIZE:
            raise ValueError(f"GXP parameter table base {base:#x} overlaps 0x68-byte header")
        if base > size_field or table_end > size_field:
            raise ValueError(f"GXP parameter table [{base:#x}..{table_end:#x}) exceeds size {size_field:#x}")
        for i in range(param_count):
            off = base + 16 * i
            name_rel, word, _, _, arr_sz, res_idx = struct.unpack_from("<iHBBII", payload, off)
            name_start = off + name_rel
            if name_start < GXP_HEADER_SIZE or name_start >= size_field:
                raise ValueError(f"GXP param {i} name offset {name_start:#x} out of bounds")
            nul = payload.find(b"\x00", name_start, size_field)
            if nul < 0:
                raise ValueError(f"GXP param {i} name unterminated")
            name = payload[name_start:nul].decode("ascii")
            params.append(
                GxpParam(
                    name=name,
                    category=word & 0xF,
                    ptype=(word >> 4) & 0xF,
                    components=(word >> 8) & 0xF,
                    container=(word >> 12) & 0xF,
                    array_size=arr_sz,
                    resource_index=res_idx,
                )
            )
    return GxpInfo(
        size_field=size_field,
        is_fragment=is_fragment,
        default_uniform_words=uniform_words,
        params=tuple(params),
    )


def validate_gxp_params(gxp: GxpInfo) -> List[str]:
    """Check GXP parameters against direct-GXM backend contract."""
    bad: List[str] = []
    spans: List[Tuple[int, int, str]] = []
    for p in gxp.params:
        if p.category == 0:  # SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE
            if p.resource_index >= GXP_MAX_ATTR_REGISTER or (p.resource_index % 4) != 0:
                bad.append(
                    f"attribute {p.name!r}: register {p.resource_index} "
                    f"(must be multiple of 4 below {GXP_MAX_ATTR_REGISTER})"
                )
        elif p.category == 1:  # SCE_GXM_PARAMETER_CATEGORY_UNIFORM
            if p.container != GXP_DEFAULT_UNIFORM_CONTAINER:
                bad.append(
                    f"uniform {p.name!r}: container {p.container} "
                    f"(expected default buffer {GXP_DEFAULT_UNIFORM_CONTAINER})"
                )
            if p.ptype not in (0, 1):  # F32=0, F16=1
                bad.append(f"uniform {p.name!r}: unsupported type {p.ptype}")
            rows = p.array_size if p.array_size >= 1 else 1
            comps = p.components if p.components >= 1 else 1
            elem_bytes = 4 if p.ptype == 0 else 2
            words_per_row = (comps * elem_bytes + 3) // 4
            end = p.resource_index + rows * words_per_row
            if end > gxp.default_uniform_words:
                bad.append(
                    f"uniform {p.name!r}: ends at word {end} > buffer {gxp.default_uniform_words}"
                )
            else:
                spans.append((p.resource_index, end, p.name))
        elif p.category == 2:  # SCE_GXM_PARAMETER_CATEGORY_SAMPLER
            if p.resource_index >= GXP_MAX_SAMPLER_UNITS:
                bad.append(
                    f"sampler {p.name!r}: unit {p.resource_index} >= {GXP_MAX_SAMPLER_UNITS}"
                )
        else:
            bad.append(f"param {p.name!r}: unsupported category {p.category}")

    spans.sort()
    for a, b in zip(spans, spans[1:]):
        if b[0] < a[1]:
            bad.append(f"uniforms {a[2]!r} and {b[2]!r} overlap in default buffer")
    if gxp.default_uniform_words > 0 and not spans:
        bad.append(f"{gxp.default_uniform_words} default uniform words declared with no uniform parameters")
    return bad


# ---------------------------------------------------------------------------
# Pack / Card Cache I/O ('MLHG' default, 'MP5G' optional via --magic)
# ---------------------------------------------------------------------------
@dataclasses.dataclass
class PackEntry:
    hash_val: int
    flags: int
    payload: bytes
    offset: int


@dataclasses.dataclass
class PackScan:
    path: str
    magic: int
    version: int
    header_count: int
    abi: int
    file_size: int
    valid_end_offset: int
    entries: List[PackEntry]
    unique_entries: Dict[int, Tuple[int, bytes]]
    duplicate_hashes: List[int]
    torn_reason: Optional[str]
    torn_offset: Optional[int]
    nonzero_pad_offsets: List[int]

    @property
    def torn_bytes(self) -> int:
        return self.file_size - self.valid_end_offset


def scan_pack_bytes(data: bytes, path: str = "<memory>", *, expected_magic: int = MAGIC) -> PackScan:
    """Scan a GXM pack/cache buffer using exact gxm_shader.cpp::ScanFile rules."""
    n = len(data)
    if n > MAX_FILE_OFFSET:
        raise ValueError(f"{path}: buffer size {n} exceeds 2 GiB limit ({MAX_FILE_OFFSET})")
    if n < HDR_STRUCT.size:
        raise ValueError(f"{path}: file too short ({n} < {HDR_STRUCT.size} bytes)")
    magic, ver, hdr_count, abi = HDR_STRUCT.unpack_from(data, 0)
    if magic != expected_magic:
        raise ValueError(
            f"{path}: bad magic {format_magic(magic)} (expected {format_magic(expected_magic)})"
        )

    entries: List[PackEntry] = []
    unique: Dict[int, Tuple[int, bytes]] = {}
    dupes: List[int] = []
    nonzero_pads: List[int] = []
    torn_reason: Optional[str] = None
    torn_offset: Optional[int] = None

    pos = HDR_STRUCT.size
    while pos < n:
        if n - pos < ENT_STRUCT.size:
            torn_reason = f"truncated entry header ({n - pos} trailing bytes)"
            torn_offset = pos
            break
        h, size, flags = ENT_STRUCT.unpack_from(data, pos)
        aligned = align16(size)
        if n - pos - ENT_STRUCT.size < aligned:
            torn_reason = (
                f"truncated entry payload (hash {h:016x}, need {aligned} aligned bytes, "
                f"have {n - pos - ENT_STRUCT.size})"
            )
            torn_offset = pos
            break
        nxt = pos + ENT_STRUCT.size + aligned
        if nxt > MAX_FILE_OFFSET:
            torn_reason = f"entry exceeds 2 GiB offset limit ({nxt})"
            torn_offset = pos
            break
        payload = data[pos + ENT_STRUCT.size : pos + ENT_STRUCT.size + size]
        if flags != 0:
            expected = entry_sum(payload)
            if flags != expected:
                torn_reason = (
                    f"checksum mismatch (hash {h:016x}, flags 0x{flags:08x} != expected 0x{expected:08x})"
                )
                torn_offset = pos
                break
        pad = data[pos + ENT_STRUCT.size + size : nxt]
        if any(pad):
            nonzero_pads.append(pos)
        entries.append(PackEntry(hash_val=h, flags=flags, payload=payload, offset=pos))
        if h in unique:
            dupes.append(h)
        unique[h] = (flags, payload)
        pos = nxt

    return PackScan(
        path=path,
        magic=magic,
        version=ver,
        header_count=hdr_count,
        abi=abi,
        file_size=n,
        valid_end_offset=pos,
        entries=entries,
        unique_entries=unique,
        duplicate_hashes=dupes,
        torn_reason=torn_reason,
        torn_offset=torn_offset,
        nonzero_pad_offsets=nonzero_pads,
    )


def scan_pack_file(path: str, *, expected_magic: int = MAGIC) -> PackScan:
    data = _read_bounded_file(path)
    return scan_pack_bytes(data, path=path, expected_magic=expected_magic)


def serialize_pack(
    version: int,
    abi: int,
    entries: Dict[int, Tuple[int, bytes]],
    *,
    checksum_mode: str = "zero",
    magic: int = MAGIC,
) -> bytes:
    """Serialize a GXM pack deterministically (sorted by hash, 16-byte aligned).

    checksum_mode:
      'zero'     : write flags=0 (standard read-only release pack format)
      'compute'  : write flags=entry_sum(payload) (card cache format)
      'preserve' : keep each entry's existing flags value
    """
    if checksum_mode not in ("zero", "compute", "preserve"):
        raise ValueError(f"invalid checksum_mode: {checksum_mode}")
    chunks: List[bytes] = [HDR_STRUCT.pack(magic, version, len(entries), abi)]
    for h in sorted(entries.keys()):
        old_flags, payload = entries[h]
        if checksum_mode == "zero":
            fl = 0
        elif checksum_mode == "compute":
            fl = entry_sum(payload)
        else:
            fl = old_flags
        pad_len = align16(len(payload)) - len(payload)
        chunks.append(ENT_STRUCT.pack(h, len(payload), fl))
        chunks.append(payload)
        if pad_len:
            chunks.append(b"\x00" * pad_len)
    return b"".join(chunks)


def write_bytes_atomic(path: str, data: bytes) -> None:
    parent = os.path.dirname(os.path.abspath(path))
    os.makedirs(parent, exist_ok=True)
    fd, tmp_path = tempfile.mkstemp(prefix=".gxm_pack.", suffix=".part", dir=parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_path, path)
    except Exception:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise


# ---------------------------------------------------------------------------
# MHSHTXT1 (.mhs) Shader Dump I/O (bit-exact with mhs_tool.cpp & gxm_shader.cpp)
# ---------------------------------------------------------------------------
@dataclasses.dataclass
class MhsDump:
    profile_word: int
    gen: int
    records: List[Tuple[int, bytes]]  # (kind, payload)
    truncated: bool = False


def read_mhs_bytes(data: bytes, path: str = "<memory>") -> MhsDump:
    if len(data) > MAX_FILE_OFFSET:
        raise ValueError(f"{path}: MHS buffer size {len(data)} exceeds 2 GiB limit")
    if len(data) < MHS_HDR_STRUCT.size:
        raise ValueError(f"{path}: MHS file too short ({len(data)} < {MHS_HDR_STRUCT.size} bytes)")
    magic, profile_word, gen, _ = MHS_HDR_STRUCT.unpack_from(data, 0)
    if magic != MHS_MAGIC:
        raise ValueError(f"{path}: not an MHSHTXT1 shader dump (magic {magic!r})")
    records: List[Tuple[int, bytes]] = []
    truncated = False
    pos = MHS_HDR_STRUCT.size
    n = len(data)
    while pos < n:
        if n - pos < MHS_REC_STRUCT.size:
            truncated = True
            break
        kind, length = MHS_REC_STRUCT.unpack_from(data, pos)
        pos += MHS_REC_STRUCT.size
        if length > n - pos:
            truncated = True
            break
        payload = data[pos : pos + length]
        records.append((kind, payload))
        padded = align4(length)
        if padded > n - pos:
            truncated = True
            break
        pos += padded
    return MhsDump(profile_word=profile_word, gen=gen, records=records, truncated=truncated)


def read_mhs_file(path: str) -> MhsDump:
    return read_mhs_bytes(_read_bounded_file(path), path=path)


def serialize_mhs(profile_word: int, gen: int, records: Sequence[Tuple[int, bytes]]) -> bytes:
    chunks: List[bytes] = [MHS_HDR_STRUCT.pack(MHS_MAGIC, profile_word, gen, 0)]
    for kind, payload in records:
        chunks.append(MHS_REC_STRUCT.pack(kind, len(payload)))
        chunks.append(payload)
        pad_len = align4(len(payload)) - len(payload)
        if pad_len:
            chunks.append(b"\x00" * pad_len)
    return b"".join(chunks)


def strip_glsl_version_prefix(text: bytes) -> bytes:
    if text.startswith(GLSL_VERSION_PREFIX):
        return text[len(GLSL_VERSION_PREFIX) :]
    return text


def ensure_glsl_version_prefix(text: bytes) -> bytes:
    if text.startswith(GLSL_VERSION_PREFIX):
        return text
    return GLSL_VERSION_PREFIX + text


# ---------------------------------------------------------------------------
# Subcommand implementations
# ---------------------------------------------------------------------------
def cmd_merge(args: argparse.Namespace) -> int:
    magic = parse_magic(args.magic)
    merged: Dict[int, Tuple[int, bytes]] = {}
    version: Optional[int] = None
    abi: Optional[int] = None

    for path in args.inputs:
        scan = scan_pack_file(path, expected_magic=magic)
        if scan.torn_reason:
            if args.strict:
                print(f"ERROR: {path}: torn tail at {scan.torn_offset}: {scan.torn_reason}", file=sys.stderr)
                return 1
            print(
                f"WARN: {path}: dropped {scan.torn_bytes} torn tail bytes at offset {scan.torn_offset} ({scan.torn_reason})",
                file=sys.stderr,
            )
        if abi is not None and (scan.version, scan.abi) != (version, abi):
            print(
                f"ERROR: {path}: version {scan.version} abi {scan.abi:08x} differs from "
                f"version {version} abi {abi:08x}; refusing to mix incompatible shader ABIs",
                file=sys.stderr,
            )
            return 1
        version, abi = scan.version, scan.abi
        merged.update(scan.unique_entries)

    assert version is not None and abi is not None
    mode = "compute" if args.checksums else ("preserve" if args.preserve_flags else "zero")
    out_bytes = serialize_pack(version, abi, merged, checksum_mode=mode, magic=magic)
    write_bytes_atomic(args.output, out_bytes)
    print(
        f"{args.output}: {len(merged)} unique entries, magic {format_magic(magic)}, "
        f"version {version}, abi {abi:08x}, {len(out_bytes)} bytes"
    )
    return 0


def cmd_inspect(args: argparse.Namespace) -> int:
    magic = parse_magic(args.magic)
    scan = scan_pack_file(args.file, expected_magic=magic)
    total_payload = sum(len(b) for _, b in scan.unique_entries.values())
    checksummed = sum(1 for fl, _ in scan.unique_entries.values() if fl != 0)
    print(f"file          : {scan.path} ({scan.file_size} bytes)")
    print(f"magic         : {format_magic(scan.magic)}")
    print(f"version       : {scan.version}")
    print(f"abi           : 0x{scan.abi:08x}")
    print(f"header count  : {scan.header_count}")
    print(f"valid records : {len(scan.entries)} ({len(scan.unique_entries)} unique, {len(scan.duplicate_hashes)} duplicates)")
    print(f"payload bytes : {total_payload} ({checksummed} checksummed)")
    if scan.torn_reason:
        print(f"torn tail     : YES at offset {scan.torn_offset} ({scan.torn_bytes} bytes: {scan.torn_reason})")
    else:
        print("torn tail     : none")

    vs_count = fs_count = gxp_bad = 0
    vs_bytes = fs_bytes = 0
    gxp_map: Dict[int, Optional[GxpInfo]] = {}
    if not args.no_gxp_check:
        for h, (_, payload) in scan.unique_entries.items():
            try:
                info = parse_gxp(payload)
                gxp_map[h] = info
                if info.is_fragment:
                    fs_count += 1
                    fs_bytes += len(payload)
                else:
                    vs_count += 1
                    vs_bytes += len(payload)
            except (ValueError, struct.error, UnicodeDecodeError):
                gxp_map[h] = None
                gxp_bad += 1
        vs_avg = (vs_bytes // vs_count) if vs_count else 0
        fs_avg = (fs_bytes // fs_count) if fs_count else 0
        print(f"GXP summary   : {vs_count} vertex (avg {vs_avg} B), {fs_count} fragment (avg {fs_avg} B), {gxp_bad} invalid")

    if args.entries:
        for h in sorted(scan.unique_entries.keys()):
            fl, payload = scan.unique_entries[h]
            stage = "?"
            if h in gxp_map:
                info = gxp_map[h]
                stage = ("F" if info.is_fragment else "V") if info is not None else "BAD"
            print(f"  {h:016x}  stage={stage:<3}  size={len(payload):6d}  flags=0x{fl:08x}")
    return 0


@dataclasses.dataclass
class TextsCoverage:
    total_unique: int
    covered: int
    missing: int
    truncated_dumps: List[str]


def verify_pack_file(
    path: str,
    *,
    expected_magic: int = MAGIC,
    expected_version: Optional[int] = None,
    expected_abi: Optional[int] = None,
    allow_zero_count: bool = False,
    check_gxp: bool = True,
    texts_paths: Sequence[str] = (),
    require_complete: bool = False,
) -> Tuple[List[str], PackScan, Optional[TextsCoverage]]:
    """Run full integrity verification and return (errors, scan, texts_coverage)."""
    errors: List[str] = []
    scan = scan_pack_file(path, expected_magic=expected_magic)

    if scan.abi == 0:
        errors.append("ABI word is 0 (unstamped pre-ABI file would be rejected by console)")
    if expected_version is not None and scan.version != expected_version:
        errors.append(f"version {scan.version} != expected {expected_version}")
    if expected_abi is not None and scan.abi != expected_abi:
        errors.append(f"abi 0x{scan.abi:08x} != expected 0x{expected_abi:08x}")

    if scan.torn_reason:
        errors.append(f"torn/damaged tail at offset {scan.torn_offset} ({scan.torn_bytes} bytes): {scan.torn_reason}")
    if scan.duplicate_hashes:
        errors.append(f"{len(scan.duplicate_hashes)} duplicate hash(es) (first: {scan.duplicate_hashes[0]:016x})")
    if scan.nonzero_pad_offsets:
        errors.append(f"{len(scan.nonzero_pad_offsets)} entry padding region(s) contain non-zero bytes")

    if scan.header_count != len(scan.unique_entries):
        if not (allow_zero_count and scan.header_count == 0):
            errors.append(
                f"header count {scan.header_count} != {len(scan.unique_entries)} unique entries"
            )

    parsed_gxp: Dict[int, GxpInfo] = {}
    if check_gxp:
        for h, (_, payload) in sorted(scan.unique_entries.items()):
            try:
                gxp = parse_gxp(payload)
            except (ValueError, struct.error, UnicodeDecodeError) as exc:
                errors.append(f"entry {h:016x}: invalid GXP binary: {exc}")
                continue
            parsed_gxp[h] = gxp
            for issue in validate_gxp_params(gxp):
                errors.append(f"entry {h:016x}: {issue}")

    coverage: Optional[TextsCoverage] = None
    if texts_paths:
        expected_hashes: Dict[int, bool] = {}
        truncated_dumps: List[str] = []
        for tpath in texts_paths:
            dump = read_mhs_file(tpath)
            if dump.truncated:
                truncated_dumps.append(tpath)
                errors.append(f"texts dump {tpath}: truncated tail record detected")
            for kind, raw in dump.records:
                if kind not in (1, 2, 3):
                    errors.append(f"texts dump {tpath}: invalid record kind {kind}")
                    continue
                if kind not in (1, 2):
                    continue
                frag = kind == 2
                stripped = strip_glsl_version_prefix(raw)
                expected_hashes[shader_hash(frag, stripped, scan.version)] = frag

        missing_hashes: List[int] = []
        for h, want_frag in expected_hashes.items():
            if h not in scan.unique_entries:
                missing_hashes.append(h)
            elif h in parsed_gxp and parsed_gxp[h].is_fragment != want_frag:
                errors.append(
                    f"entry {h:016x}: stage mismatch (GXP is {'F' if parsed_gxp[h].is_fragment else 'V'}, "
                    f"dump text is {'F' if want_frag else 'V'})"
                )

        coverage = TextsCoverage(
            total_unique=len(expected_hashes),
            covered=len(expected_hashes) - len(missing_hashes),
            missing=len(missing_hashes),
            truncated_dumps=truncated_dumps,
        )
        if require_complete and missing_hashes:
            errors.append(
                f"missing {len(missing_hashes)} of {len(expected_hashes)} shaders from dump(s) "
                f"(first: {missing_hashes[0]:016x})"
            )

    return errors, scan, coverage


def cmd_verify(args: argparse.Namespace) -> int:
    magic = parse_magic(args.magic)
    expected_abi = int(args.expected_abi, 16) if args.expected_abi else None
    errors, scan, coverage = verify_pack_file(
        args.file,
        expected_magic=magic,
        expected_version=args.expected_version,
        expected_abi=expected_abi,
        allow_zero_count=args.allow_zero_count,
        check_gxp=not args.no_gxp_check,
        texts_paths=args.texts or (),
        require_complete=args.require_complete,
    )

    if coverage is not None:
        print(
            f"texts coverage: {coverage.covered}/{coverage.total_unique} shaders in pack "
            f"({coverage.missing} missing)"
        )

    if errors:
        for err in errors:
            print(f"FAIL: {args.file}: {err}", file=sys.stderr)
        print(f"verify: {args.file}: {len(errors)} error(s)", file=sys.stderr)
        return 1

    print(
        f"OK: {args.file}: {len(scan.unique_entries)} entries, "
        f"magic {format_magic(scan.magic)}, version {scan.version}, "
        f"abi 0x{scan.abi:08x}, {scan.file_size} bytes"
    )
    return 0


def cmd_prune_torn(args: argparse.Namespace) -> int:
    if not args.in_place and not args.output:
        print("ERROR: specify OUT.gxc or --in-place", file=sys.stderr)
        return 2
    magic = parse_magic(args.magic)
    out_path = args.input if args.in_place else args.output
    scan = scan_pack_file(args.input, expected_magic=magic)
    if args.in_place and scan.file_size > HDR_STRUCT.size and len(scan.unique_entries) == 0 and not args.force:
        print(
            f"ERROR: {args.input}: refusing --in-place truncation of non-empty file "
            f"({scan.file_size} bytes) to 0 entries without --force",
            file=sys.stderr,
        )
        return 1
    mode = "zero" if args.strip_checksums else "preserve"
    clean_bytes = serialize_pack(scan.version, scan.abi, scan.unique_entries, checksum_mode=mode, magic=magic)
    write_bytes_atomic(out_path, clean_bytes)
    print(
        f"{out_path}: recovered {len(scan.unique_entries)} unique entries "
        f"(dropped {scan.torn_bytes} torn bytes, {len(scan.duplicate_hashes)} duplicates) -> {len(clean_bytes)} bytes"
    )
    return 0


def cmd_from_mhs(args: argparse.Namespace) -> int:
    magic = parse_magic(args.magic)
    existing_hashes = set()
    cache_version = args.cache_version
    if args.existing_pack:
        pack_scan = scan_pack_file(args.existing_pack, expected_magic=magic)
        existing_hashes = set(pack_scan.unique_entries.keys())
        if cache_version is None:
            cache_version = pack_scan.version
    if cache_version is None:
        cache_version = DEFAULT_CACHE_VERSION

    profile_word: Optional[int] = int(args.profile_word, 16) if args.profile_word else None
    gen: Optional[int] = args.gen

    seen_keys = set()
    out_records: List[Tuple[int, bytes]] = []
    manifest_rows: List[Tuple[int, str, int]] = []
    skipped_pairs = 0
    skipped_dupes = 0
    skipped_existing = 0

    for path in args.inputs:
        dump = read_mhs_file(path)
        if dump.truncated:
            print(f"WARN: {path}: truncated tail record dropped; complete records kept", file=sys.stderr)
        if profile_word is None:
            profile_word = dump.profile_word
        elif not args.profile_word and dump.profile_word != profile_word:
            print(
                f"ERROR: {path}: profile word 0x{dump.profile_word:016x} != 0x{profile_word:016x}",
                file=sys.stderr,
            )
            return 1
        if gen is None:
            gen = dump.gen
        elif args.gen is None and dump.gen != gen:
            print(f"ERROR: {path}: shader gen {dump.gen} != {gen}", file=sys.stderr)
            return 1

        for kind, raw in dump.records:
            if kind not in (1, 2, 3):
                print(
                    f"ERROR: {path}: corrupt/unknown MHS record kind {kind} (expected 1, 2, or 3)",
                    file=sys.stderr,
                )
                return 1
            if kind == 3:
                skipped_pairs += 1
                continue
            frag = kind == 2
            stripped = strip_glsl_version_prefix(raw)
            key = (kind, stripped)
            if key in seen_keys:
                skipped_dupes += 1
                continue
            seen_keys.add(key)
            h = shader_hash(frag, stripped, cache_version)
            if h in existing_hashes:
                skipped_existing += 1
                continue
            normalized = ensure_glsl_version_prefix(stripped)
            out_records.append((kind, normalized))
            manifest_rows.append((h, "F" if frag else "V", len(stripped)))

    assert profile_word is not None and gen is not None
    # Stable deterministic order: vertex shaders first, then fragment shaders, sorted by hash.
    paired = sorted(zip(manifest_rows, out_records), key=lambda item: (item[1][0], item[0][0]))
    sorted_records = [rec for _, rec in paired]
    sorted_manifest = [row for row, _ in paired]

    out_bytes = serialize_mhs(profile_word, gen, sorted_records)
    write_bytes_atomic(args.output, out_bytes)

    if args.manifest:
        lines = [
            f"# profile_word={profile_word:016x} gen={gen} cache_version={cache_version} count={len(sorted_manifest)}\n"
        ]
        for h, stage, slen in sorted_manifest:
            lines.append(f"{h:016x} {stage} {slen}\n")
        write_bytes_atomic(args.manifest, "".join(lines).encode("utf-8"))

    vs_n = sum(1 for k, _ in sorted_records if k == 1)
    fs_n = sum(1 for k, _ in sorted_records if k == 2)
    print(
        f"{args.output}: {len(sorted_records)} shaders ({vs_n} VS, {fs_n} FS), "
        f"profile 0x{profile_word:016x}, gen {gen}, "
        f"dropped {skipped_pairs} pairs / {skipped_dupes} dupes / {skipped_existing} already in pack"
    )
    return 0


def cmd_abi(args: argparse.Namespace) -> int:
    s = abi_string(
        translator=args.translator,
        gen=args.gen,
        cache=args.cache,
        opt=args.opt,
        fastmath=args.fastmath,
        vsprec=args.vsprec,
        fsprec=args.fsprec,
        vsint=args.vsint,
        fsint=args.fsint,
    )
    w = abi_word(s)
    print(f"abi_word   : 0x{w:08x}")
    print(f"abi_string : {s}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="gxm_pack.py",
        description="Melee HD 1.2 GXM shader pack ('MLHG') and MHS dump ('MHSHTXT1') tool.",
    )
    sub = p.add_subparsers(dest="cmd", required=True)

    pm = sub.add_parser("merge", help="Merge one or more .gxc / .pack files into a clean pack")
    pm.add_argument("output", help="Output pack path (.pack / .gxc)")
    pm.add_argument("inputs", nargs="+", help="Input .gxc / .pack files (later inputs win)")
    pm.add_argument("--magic", default="MLHG", help="Pack magic: MLHG (default), MP5G, or hex")
    pm.add_argument("--strict", action="store_true", help="Fail instead of dropping torn tail entries")
    flag_grp = pm.add_mutually_exclusive_group()
    flag_grp.add_argument("--checksums", action="store_true", help="Write XXH32 entry checksums into flags")
    flag_grp.add_argument("--preserve-flags", action="store_true", help="Preserve input entry flags")
    pm.set_defaults(func=cmd_merge)

    pi = sub.add_parser("inspect", help="Inspect a GXM shader pack or console cache")
    pi.add_argument("file", help="Input .pack / .gxc file")
    pi.add_argument("--magic", default="MLHG", help="Pack magic: MLHG (default), MP5G, or hex")
    pi.add_argument("--entries", action="store_true", help="List every entry")
    pi.add_argument("--no-gxp-check", action="store_true", help="Skip GXP header parsing")
    pi.set_defaults(func=cmd_inspect)

    pv = sub.add_parser("verify", help="Verify pack integrity, ABI, checksums, GXP headers, and dump coverage")
    pv.add_argument("file", help="Input .pack / .gxc file")
    pv.add_argument("--magic", default="MLHG", help="Pack magic: MLHG (default), MP5G, or hex")
    pv.add_argument("--expected-version", type=int, default=None, help="Expected cache version (e.g. 2)")
    pv.add_argument("--expected-abi", default=None, help="Expected 32-bit ABI word in hex")
    pv.add_argument("--allow-zero-count", action="store_true", help="Allow header count == 0 (raw appended cache)")
    pv.add_argument("--no-gxp-check", action="store_true", help="Skip GXP binary payload header checks")
    pv.add_argument("--texts", action="append", default=[], help="MHSHTXT1 shader dump(s) to check coverage against")
    pv.add_argument("--require-complete", action="store_true", help="Fail if any shader from --texts is missing")
    pv.set_defaults(func=cmd_verify)

    pp = sub.add_parser("prune-torn", help="Recover valid entries before a torn/corrupted tail")
    pp.add_argument("input", help="Input .gxc cache file")
    pp.add_argument("output", nargs="?", default=None, help="Output clean .gxc file")
    pp.add_argument("--magic", default="MLHG", help="Pack magic: MLHG (default), MP5G, or hex")
    pp.add_argument("--in-place", action="store_true", help="Overwrite input atomically in place")
    pp.add_argument("--force", action="store_true", help="Allow --in-place truncation of non-empty file to 0 entries")
    pp.add_argument("--strip-checksums", action="store_true", help="Zero out entry checksum flags")
    pp.set_defaults(func=cmd_prune_torn)

    pf = sub.add_parser("from-mhs", help="Convert Melee shaderlist.mhs into a GXM precompile dump")
    pf.add_argument("inputs", nargs="+", help="Input MHSHTXT1 .mhs file(s)")
    pf.add_argument("-o", "--output", required=True, help="Output clean MHSHTXT1 file for ShaderPrecompileDump")
    pf.add_argument("--magic", default="MLHG", help="Pack magic for --existing-pack: MLHG (default), MP5G, or hex")
    pf.add_argument("--existing-pack", default=None, help="Subtract shaders already in this GXM pack")
    pf.add_argument("--cache-version", type=int, default=None, help="GXM cache version for hash calculation (default: pack version or 2)")
    pf.add_argument("--profile-word", default=None, help="Override 64-bit profile word (hex)")
    pf.add_argument("--gen", type=int, default=None, help="Override shader gen version")
    pf.add_argument("--manifest", default=None, help="Write sorted hash/stage manifest text file")
    pf.set_defaults(func=cmd_from_mhs)

    pa = sub.add_parser("abi", help="Compute exact AbiWord from compiler/translator parameters")
    pa.add_argument("--translator", type=int, default=3)
    pa.add_argument("--gen", type=int, default=3)
    pa.add_argument("--cache", type=int, default=DEFAULT_CACHE_VERSION)
    pa.add_argument("--opt", type=int, default=3)
    pa.add_argument("--fastmath", type=int, default=1)
    pa.add_argument("--vsprec", type=int, default=0)
    pa.add_argument("--fsprec", type=int, default=1)
    pa.add_argument("--vsint", type=int, default=0)
    pa.add_argument("--fsint", type=int, default=1)
    pa.set_defaults(func=cmd_abi)

    return p


def _self_test_hashes() -> None:
    assert xxh32(b"", 0) == 0x02CC5D05
    assert xxh32(b"abc", 0) == 0x32D153FF
    assert xxh64(b"", 0) == 0xEF46DB3751D8E999
    assert xxh64(b"abc", 0) == 0x44BC2CF5AD770999


def main(argv: Optional[Sequence[str]] = None) -> int:
    _self_test_hashes()
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
