"""Bulk offline GLES3+ shader extractor for Honkai Impact 3rd v7.0 Offline.

Scans:
  1. switch/Honkai-Impact-3rd-nx/base.apk  (assets/bin/Data/*, merging .split0..N)
  2. ALL 333 StreamingAsb/android/*.wmv    (miHoYo scrambled UnityFS + mr0k AES-128/MT19937_64 blocks)

Derives the mr0k decryption keys directly from switch/Honkai-Impact-3rd-nx/lib/libunity.so.
Extracts every GLES3+ (platform 9) vertex & fragment shader, normalizes fragment shader
precision headers to match libunity.so's runtime injection, deduplicates globally by
(fnv1a_64(body.rstrip(b"\\r\\n")), kind), and writes:
  .tmp/extracted_shaders/sh_<hash16>_<vs|fs>.glsl
  .tmp/extracted_shaders/manifest.json
"""

from __future__ import annotations

import concurrent.futures
import glob
import json
import os
import re
import struct
import sys
import time
import zipfile
import io
from pathlib import Path

import lz4.block

ROOT = Path(r"e:\!port\Honkai Impact 3rd")
LIBUNITY_PATH = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "lib" / "libunity.so"
APK_PATH = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "base.apk"
_WMV_DIR_FILES = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "files" / "StreamingAsb" / "android"
_WMV_DIR_RES = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "resources" / "StreamingAsb" / "android"
WMV_DIR = _WMV_DIR_FILES if any(_WMV_DIR_FILES.glob("*.wmv")) else _WMV_DIR_RES
OUT_DIR = ROOT / ".tmp" / "extracted_shaders"
RUNTIME_DUMP_DIR = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "logs" / "shaders"

SBOX = (
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
)
INV_SBOX = [0] * 256
for _i, _v in enumerate(SBOX):
    INV_SBOX[_v] = _i


def _gmul(a: int, b: int) -> int:
    p = 0
    for _ in range(8):
        if b & 1:
            p ^= a
        hi = a & 0x80
        a = (a << 1) & 0xFF
        if hi:
            a ^= 0x1B
        b >>= 1
    return p


GM9 = [_gmul(x, 9) for x in range(256)]
GM11 = [_gmul(x, 11) for x in range(256)]
GM13 = [_gmul(x, 13) for x in range(256)]
GM14 = [_gmul(x, 14) for x in range(256)]

RE_SPLIT_SEP = re.compile(rb"\r?\n#endif\r?\n#ifdef FRAGMENT\r?\n")
RE_TRAIL_ENDIF = re.compile(rb"\r?\n#endif\r?\n?$")


def fnv1a_64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


class MT19937_64:
    def __init__(self, seed: int):
        mt = [0] * 312
        mt[0] = seed & 0xFFFFFFFFFFFFFFFF
        for i in range(1, 312):
            mt[i] = (6364136223846793005 * (mt[i - 1] ^ (mt[i - 1] >> 62)) + i) & 0xFFFFFFFFFFFFFFFF
        self.mt = mt
        self.idx = 0

    def next(self) -> int:
        idx = self.idx
        nxt = (idx + 1) % 312
        x = (self.mt[idx] & 0xFFFFFFFF80000000) | (self.mt[nxt] & 0x7FFFFFFF)
        xA = (x >> 1) ^ (0xB5026F5AA96619E9 if (x & 1) else 0)
        self.mt[idx] = self.mt[(idx + 156) % 312] ^ xA
        y = self.mt[idx]
        self.idx = nxt
        y ^= (y >> 29) & 0x5555555555555555
        y ^= (y << 17) & 0x71D67FFFEDA60000
        y ^= (y << 37) & 0xFFF7EEE000000000
        y ^= (y >> 43)
        return y & 0xFFFFFFFFFFFFFFFF


def derive_mr0k_keys(libunity_path: Path) -> tuple[list[bytes], bytes, list[int], bytes]:
    sb = libunity_path.read_bytes()
    e_phoff, = struct.unpack_from("<Q", sb, 32)
    e_phentsize, e_phnum = struct.unpack_from("<HH", sb, 54)
    segs = []
    for i in range(e_phnum):
        pt, _, po, pv, _, pfs, _, _ = struct.unpack_from("<IIQQQQQQ", sb, e_phoff + i * e_phentsize)
        if pt == 1:
            segs.append((pv, pv + pfs, po))

    def va2off(va: int) -> int:
        for s, e, o in segs:
            if s <= va < e:
                return o + (va - s)
        raise ValueError(f"VA {hex(va)} not found in PT_LOAD")

    company = b"miHoYo Co.,Ltd."
    mt = MT19937_64(0x653498)
    buf = bytearray()
    for _ in range(4):
        buf.extend(struct.pack("<Q", mt.next()))
    clen = min(len(company), 32)
    off = mt.next() % (32 - clen)
    buf[off:off + clen] = company[:clen]
    seed_buf = bytearray(32)
    for i in range(4):
        struct.pack_into("<Q", seed_buf, i * 8, struct.unpack_from("<Q", buf, i * 8)[0] ^ mt.next())

    seed0, seed1 = struct.unpack_from("<QQ", seed_buf, 0)
    mt_main = MT19937_64(seed0)
    off_k = mt_main.next() & 0x1FF

    base_o = va2off(0x1CE1160)
    rk_masked = bytearray(0xB00)
    for i in range(0x160):
        a, = struct.unpack_from("<Q", sb, base_o + off_k + i * 8)
        b, = struct.unpack_from("<Q", sb, base_o + 0x1000 + i * 8)
        struct.pack_into("<Q", rk_masked, i * 8, a ^ b ^ seed1)

    rk = []
    for r in range(11):
        round_bytes = bytearray(16)
        for i in range(16):
            v = 0
            base = (r * 16 + i) * 16
            for j in range(16):
                v ^= rk_masked[base + j]
            round_bytes[i] = v
        rk.append(bytes(round_bytes))

    const_key = bytes(
        sb[base_o + 0xB00 + 2 * off_k + i] ^ sb[base_o + 0x1000 + 2 * off_k + i] ^ seed_buf[16 + i]
        for i in range(16)
    )
    iv_table = [mt_main.next() for _ in range(128)]
    sbox_o = va2off(0x1CE3160)
    sbox_mr0k = sb[sbox_o:sbox_o + 1024]
    return rk, const_key, iv_table, sbox_mr0k


# Worker-local globals (populated once per process via initializer)
_G_RK: list[bytes] = []
_G_CONST_KEY: bytes = b""
_G_IV_TABLE: list[int] = []
_G_SBOX_MR0K: bytes = b""
_G_UNITYPY = None


def _init_worker(rk: list[bytes], const_key: bytes, iv_table: list[int], sbox_mr0k: bytes) -> None:
    global _G_RK, _G_CONST_KEY, _G_IV_TABLE, _G_SBOX_MR0K, _G_UNITYPY
    _G_RK = rk
    _G_CONST_KEY = const_key
    _G_IV_TABLE = iv_table
    _G_SBOX_MR0K = sbox_mr0k

    # Patch UnityPy once per worker for miHoYo 2017.4.18f1\n2 version & AssetBundle fields
    import UnityPy
    from UnityPy.helpers.Tpk import UnityVersion
    from UnityPy.files.ObjectReader import ObjectReader

    if not getattr(UnityPy, "_bh3_patched", False):
        orig_from_list = UnityVersion.fromList

        @staticmethod
        def _safe_from_list(*args):
            return orig_from_list(*args[:4])

        UnityVersion.fromList = _safe_from_list

        orig_read_tt = ObjectReader.read_typetree

        class _DummyAB:
            m_Container = []

        def _safe_read_tt(self, *args, **kwargs):
            try:
                return orig_read_tt(self, *args, **kwargs)
            except Exception:
                return _DummyAB()

        ObjectReader.read_typetree = _safe_read_tt
        UnityPy._bh3_patched = True

    _G_UNITYPY = UnityPy


def aes_dec_equiv(blk: bytes, rk: list[bytes]) -> bytes:
    s = [blk[i] ^ rk[0][i] for i in range(16)]
    for r in range(1, 10):
        s = [INV_SBOX[s[i]] for i in (0, 13, 10, 7, 4, 1, 14, 11, 8, 5, 2, 15, 12, 9, 6, 3)]
        kr = rk[r]
        ns = [0] * 16
        for c in range(4):
            a0, a1, a2, a3 = s[4 * c], s[4 * c + 1], s[4 * c + 2], s[4 * c + 3]
            ns[4 * c + 0] = GM14[a0] ^ GM11[a1] ^ GM13[a2] ^ GM9[a3] ^ kr[4 * c + 0]
            ns[4 * c + 1] = GM9[a0] ^ GM14[a1] ^ GM11[a2] ^ GM13[a3] ^ kr[4 * c + 1]
            ns[4 * c + 2] = GM13[a0] ^ GM9[a1] ^ GM14[a2] ^ GM11[a3] ^ kr[4 * c + 2]
            ns[4 * c + 3] = GM11[a0] ^ GM13[a1] ^ GM9[a2] ^ GM14[a3] ^ kr[4 * c + 3]
        s = ns
    s = [INV_SBOX[s[i]] for i in (0, 13, 10, 7, 4, 1, 14, 11, 8, 5, 2, 15, 12, 9, 6, 3)]
    k10 = rk[10]
    return bytes(s[i] ^ k10[i] for i in range(16))


def decompress_mihoyo_block(raw: bytes, us: int, ct: int) -> bytes:
    if ct == 0:
        return raw
    if ct == 5 and len(raw) > 255 and raw[:4] == b"mr0k":
        buf = bytearray(raw)
        rk = _G_RK
        ck = _G_CONST_KEY
        ivt = _G_IV_TABLE
        sbx = _G_SBOX_MR0K
        k1 = bytes(sbx[(i & 3) * 256 + buf[4 + i]] for i in range(16))
        k2 = bytes(buf[0x74 + i] ^ ck[i] for i in range(16))
        k3 = bytes(buf[0x84:0x94])
        t1 = aes_dec_equiv(k1, rk)
        k1 = bytes(t1[i] ^ k2[i] for i in range(16))
        t3 = aes_dec_equiv(k3, rk)
        k3 = bytes(t3[i] ^ k2[i] ^ k1[i] for i in range(16))
        n = min(0x400, ((len(buf) - 0x94) // 128) * 16)
        k1_lo, = struct.unpack_from("<Q", k1, 0)
        k2_lo, = struct.unpack_from("<Q", k2, 0)
        k3_lo, = struct.unpack_from("<Q", k3, 0)
        mix = k1_lo ^ ((k2_lo + len(buf) - 0x14) & 0xFFFFFFFFFFFFFFFF) ^ k3_lo
        for i in range(n // 8):
            v, = struct.unpack_from("<Q", buf, 0x94 + i * 8)
            struct.pack_into("<Q", buf, 0x94 + i * 8, v ^ mix ^ ivt[i])
        buf[0x84:0x94] = k3
        raw = bytes(buf[0x14:])
    elif ct not in (2, 3, 5):
        raise ValueError(f"Unsupported block compression type {ct}")
    return lz4.block.decompress(raw, uncompressed_size=us)


def decode_mihoyo_unityfs_header(b: bytes, s: int) -> tuple[int, int, int, int, int]:
    seed, = struct.unpack_from(">I", b, s + 8)
    s0 = seed
    s1 = (s0 * 0x6C078965 + 1) & 0xFFFFFFFF
    s2 = (s1 * 0x6C078965 + 1) & 0xFFFFFFFF
    s3 = (s2 * 0x6C078965 + 1) & 0xFFFFFFFF
    st = [s0, s1, s2, s3]

    def xstep() -> int:
        t = st[0] ^ ((st[0] << 11) & 0xFFFFFFFF)
        t ^= (t >> 8)
        st[0], st[1], st[2] = st[1], st[2], st[3]
        st[3] = (t ^ st[3] ^ (st[3] >> 19)) & 0xFFFFFFFF
        return st[3]

    def dec_u32(off: int) -> int:
        r = bytearray(struct.pack("<I", struct.unpack_from(">I", b, off)[0]))
        if seed:
            kb = struct.pack("<Q", (0x9E3779B185EBCA87 + (seed << 2)) & 0xFFFFFFFFFFFFFFFF)
            for i in range(4):
                r[i] ^= kb[xstep() & 7]
        return struct.unpack("<I", r)[0]

    def dec_u64(off: int) -> int:
        r = bytearray(struct.pack("<Q", struct.unpack_from(">Q", b, off)[0]))
        if seed:
            kb = struct.pack("<Q", (0x9E3779B185EBCA87 + (seed << 3)) & 0xFFFFFFFFFFFFFFFF)
            for i in range(8):
                r[i] ^= kb[xstep() & 7]
        return struct.unpack("<Q", r)[0]

    flags = dec_u32(s + 12)
    size = dec_u64(s + 16)
    ublk = dec_u32(s + 24)
    cblk = dec_u32(s + 28)
    p1 = b.index(0, s + 32)
    p2 = b.index(0, p1 + 1)
    return flags, size, ublk, cblk, p2 + 1


def has_shader_classid48(sub: bytes) -> bool:
    if len(sub) < 40:
        return False
    _, _, ver, data_off = struct.unpack_from(">IIII", sub, 0)
    if ver != 17 or data_off > len(sub):
        return False
    ef = "<" if sub[16] == 0 else ">"
    z = sub.find(b"\x00", 20)
    if z < 0 or z + 10 >= len(sub):
        return False
    pos = z + 5
    enable_tt = sub[pos]
    pos += 1
    type_cnt, = struct.unpack_from(ef + "i", sub, pos)
    pos += 4
    if type_cnt <= 0 or type_cnt > 10000:
        return False
    for _ in range(type_cnt):
        if pos + 23 > len(sub):
            return False
        cid, = struct.unpack_from(ef + "i", sub, pos)
        pos += 4
        if cid == 48:
            return True
        pos += 3 + (16 if cid == 114 else 0) + 16
        if enable_tt:
            if pos + 8 > len(sub):
                return False
            nn, sb2 = struct.unpack_from(ef + "ii", sub, pos)
            pos += 8 + nn * 24 + sb2
    return False


def _normalize_and_add_fs(fs_body: bytes, out: dict) -> None:
    fs_body = fs_body.rstrip(b"\r\n")
    if b"#version" not in fs_body[:64]:
        return
    # Unity 2017.4 runtime injects "precision highp float;\n" right before "precision highp int;\n"
    # (or after "#version 300 es\n\n") on GLES3 fragment shaders before glShaderSource().
    head = fs_body[:160]
    if b"precision highp float;" not in head and b"precision mediump float;" not in head:
        if b"precision highp int;\n" in head:
            fs_rt = fs_body.replace(
                b"precision highp int;\n",
                b"precision highp float;\nprecision highp int;\n",
                1,
            )
        else:
            nl = fs_body.find(b"\n")
            fs_rt = (
                fs_body[: nl + 1] + b"\nprecision highp float;\n" + fs_body[nl + 1 :]
                if nl >= 0
                else fs_body
            )
        out.setdefault((fnv1a_64(fs_rt), "fs"), fs_rt)
    else:
        out.setdefault((fnv1a_64(fs_body), "fs"), fs_body)


def split_gles3_blob(dec: bytes, out: dict) -> None:
    sp = 0
    n = len(dec)
    while sp < n:
        k_vs = dec.find(b"#ifdef VERTEX\n", sp)
        k_fs = dec.find(b"#ifdef FRAGMENT\n", sp)
        if k_vs < 0 and k_fs < 0:
            break
        if k_vs >= 0 and (k_fs < 0 or k_vs < k_fs):
            k = k_vs
            if k < 4:
                sp = k + 14
                continue
            slen, = struct.unpack_from("<I", dec, k - 4)
            if slen < 20 or k + slen > n:
                sp = k + 14
                continue
            prog = dec[k : k + slen]
            fi = prog.find(b"\n#endif\n#ifdef FRAGMENT\n")
            if fi >= 0:
                vs = prog[14:fi].rstrip(b"\r\n")
                fs = RE_TRAIL_ENDIF.sub(b"", prog[fi + 24 :])
                if b"#version" in vs[:64]:
                    out.setdefault((fnv1a_64(vs), "vs"), vs)
                _normalize_and_add_fs(fs, out)
            else:
                m_sep = RE_SPLIT_SEP.search(prog)
                if m_sep:
                    vs = prog[14 : m_sep.start()].rstrip(b"\r\n")
                    fs = RE_TRAIL_ENDIF.sub(b"", prog[m_sep.end() :])
                    if b"#version" in vs[:64]:
                        out.setdefault((fnv1a_64(vs), "vs"), vs)
                    _normalize_and_add_fs(fs, out)
                else:
                    vs = RE_TRAIL_ENDIF.sub(b"", prog[14:]).rstrip(b"\r\n")
                    if b"#version" in vs[:64]:
                        out.setdefault((fnv1a_64(vs), "vs"), vs)
            sp = k + slen
        else:
            # Standalone #ifdef FRAGMENT block without preceding #ifdef VERTEX
            k = k_fs
            if k < 4:
                sp = k + 16
                continue
            slen, = struct.unpack_from("<I", dec, k - 4)
            if slen < 20 or k + slen > n:
                sp = k + 16
                continue
            prog = dec[k : k + slen]
            fs = RE_TRAIL_ENDIF.sub(b"", prog[16:])
            _normalize_and_add_fs(fs, out)
            sp = k + slen

    # Pass 2: raw GLSLPROGRAM shaders (e.g. CriMana/AndroidH264Rgb) where
    # "#version 300 es" + GLSL_SUPPORT_INCLUDED preamble precedes "#ifdef VERTEX\n".
    if n >= 12:
        cnt, = struct.unpack_from("<I", dec, 0)
        if 0 < cnt <= 100000 and 4 + cnt * 8 <= n:
            for i in range(cnt):
                off, sz = struct.unpack_from("<II", dec, 4 + i * 8)
                if off + sz > n:
                    continue
                sub = dec[off : off + sz]
                kver = sub.find(b"#version")
                if kver < 4:
                    continue
                slen, = struct.unpack_from("<I", sub, kver - 4)
                if slen < 20 or kver + slen > len(sub):
                    continue
                src = sub[kver : kver + slen]
                kv = src.find(b"#ifdef VERTEX\n")
                if kv <= 0:
                    continue
                pre = src[:kv]
                kf = src.find(b"\n#endif\n#ifdef FRAGMENT\n", kv)
                if kf > kv:
                    vs = (pre + b"\n" + src[kv + 14 : kf].rstrip(b" \t\n")).rstrip(b"\r\n")
                    fs_body = RE_TRAIL_ENDIF.sub(b"", src[kf + 24 :]).rstrip(b" \t\n")
                    fs = (pre + b"\n" + fs_body).rstrip(b"\r\n")
                    out.setdefault((fnv1a_64(vs), "vs"), vs)
                    if b"GLSL_SUPPORT_INCLUDED" in fs:
                        out.setdefault((fnv1a_64(fs), "fs"), fs)
                    else:
                        _normalize_and_add_fs(fs, out)
                else:
                    m_sep = RE_SPLIT_SEP.search(src, kv)
                    if m_sep:
                        vs = (pre + b"\n" + src[kv + 14 : m_sep.start()].rstrip(b" \t\n")).rstrip(b"\r\n")
                        fs_body = RE_TRAIL_ENDIF.sub(b"", src[m_sep.end() :]).rstrip(b" \t\n")
                        fs = (pre + b"\n" + fs_body).rstrip(b"\r\n")
                        out.setdefault((fnv1a_64(vs), "vs"), vs)
                        if b"GLSL_SUPPORT_INCLUDED" in fs:
                            out.setdefault((fnv1a_64(fs), "fs"), fs)
                        else:
                            _normalize_and_add_fs(fs, out)
                    else:
                        vs = (pre + b"\n" + RE_TRAIL_ENDIF.sub(b"", src[kv + 14 :]).rstrip(b" \t\n")).rstrip(b"\r\n")
                        out.setdefault((fnv1a_64(vs), "vs"), vs)


def extract_shader_env(env, out: dict) -> tuple[int, int]:
    sh_objs = 0
    blob_errs = 0
    for obj in env.objects:
        if obj.type.name != "Shader":
            continue
        sh_objs += 1
        try:
            d = obj.read()
            plats = list(d.platforms)
            offs_l = list(d.offsets)
            clens = list(d.compressedLengths)
            dlens = list(d.decompressedLengths)
            blob = bytes(d.compressedBlob)
        except Exception:
            blob_errs += 1
            continue
        for pi, plat in enumerate(plats):
            if plat != 9:  # kShaderCompPlatformGLES3Plus
                continue
            try:
                o0 = offs_l[pi][0] if isinstance(offs_l[pi], (list, tuple)) else offs_l[pi]
                c0 = clens[pi][0] if isinstance(clens[pi], (list, tuple)) else clens[pi]
                u0 = dlens[pi][0] if isinstance(dlens[pi], (list, tuple)) else dlens[pi]
                if c0 == 0 or u0 == 0 or o0 + c0 > len(blob):
                    continue
                dec = lz4.block.decompress(blob[o0 : o0 + c0], uncompressed_size=u0)
                split_gles3_blob(dec, out)
            except Exception:
                blob_errs += 1
    return sh_objs, blob_errs


def process_wmv(wmv_path: str) -> tuple[str, int, int, int, int, list[str], dict]:
    extracted: dict = {}
    subs_ok = 0
    subs_err = 0
    sh_objs = 0
    blob_errs = 0
    err_samples: list[str] = []

    try:
        wb = Path(wmv_path).read_bytes()
    except Exception as ex:
        return (os.path.basename(wmv_path), 0, 1, 0, 0, [f"read_err: {ex}"], {})

    pos = 0
    offs = []
    while True:
        i = wb.find(b"UnityFS\x00", pos)
        if i < 0:
            break
        offs.append(i)
        pos = i + 8

    for si, s in enumerate(offs):
        try:
            # Verify plausible header before decoding
            if s + 50 > len(wb):
                continue
            fl, sz, ub, cb, he = decode_mihoyo_unityfs_header(wb, s)
            if he + cb > len(wb) or sz == 0 or ub == 0 or ub > 64 * 1024 * 1024:
                continue
            ui = decompress_mihoyo_block(wb[he : he + cb], ub, fl & 0x3F)
            p = 16
            nblk, = struct.unpack_from(">I", ui, p)
            p += 4
            blks = [struct.unpack_from(">IIH", ui, p + j * 10) for j in range(nblk)]
            p += nblk * 10
            nnod, = struct.unpack_from(">I", ui, p)
            p += 4
            nodes = []
            for _ in range(nnod):
                no, ns, nf = struct.unpack_from(">QQI", ui, p)
                p += 20
                z = ui.index(0, p)
                nodes.append((no, ns, nf, ui[p:z].decode("utf-8", "replace")))
                p = z + 1
            dp = he + cb
            chunks = []
            for us, cs, bf in blks:
                chunks.append(decompress_mihoyo_block(wb[dp : dp + cs], us, bf & 0x3F))
                dp += cs
            st = b"".join(chunks)
            subs_ok += 1
            for no, ns, _, np in nodes:
                if np.endswith((".resS", ".resource")):
                    continue
                sub = st[no : no + ns]
                if not has_shader_classid48(sub):
                    continue
                env = _G_UNITYPY.load(io.BytesIO(sub))
                so_c, be_c = extract_shader_env(env, extracted)
                sh_objs += so_c
                blob_errs += be_c
        except Exception as ex:
            subs_err += 1
            if len(err_samples) < 3:
                err_samples.append(f"sub[{si}]: {type(ex).__name__}: {ex}")

    return (os.path.basename(wmv_path), subs_ok, subs_err, sh_objs, blob_errs, err_samples, extracted)


def scan_apk(out: dict) -> tuple[int, int, int]:
    files_scanned = 0
    sh_objs = 0
    blob_errs = 0
    with zipfile.ZipFile(APK_PATH) as zf:
        groups: dict[str, list[tuple[int, str]]] = {}
        for nm in zf.namelist():
            if not nm.startswith("assets/bin/Data/"):
                continue
            m = re.match(r"^(.*)\.split(\d+)$", nm)
            if m:
                groups.setdefault(m.group(1), []).append((int(m.group(2)), nm))
            else:
                groups[nm] = [(0, nm)]
        for bnm, parts in sorted(groups.items()):
            if bnm.endswith((".resS", ".resource", ".info", ".xml", ".config", ".dat")):
                continue
            parts.sort()
            data = b"".join(zf.read(p[1]) for p in parts)
            files_scanned += 1
            if not has_shader_classid48(data):
                continue
            try:
                env = _G_UNITYPY.load(io.BytesIO(data))
                so_c, be_c = extract_shader_env(env, out)
                sh_objs += so_c
                blob_errs += be_c
            except Exception:
                blob_errs += 1
    return files_scanned, sh_objs, blob_errs


def main() -> int:
    t0 = time.time()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    # Clear old extracted .glsl files cleanly
    for old in OUT_DIR.glob("sh_*.glsl"):
        old.unlink()

    print(f"[ext] Deriving mr0k keys from {LIBUNITY_PATH} ...", flush=True)
    rk, const_key, iv_table, sbox_mr0k = derive_mr0k_keys(LIBUNITY_PATH)
    print(f"[ext] Keys derived (ConstKey={const_key.hex()}).", flush=True)

    # 1. Scan base.apk in main process
    _init_worker(rk, const_key, iv_table, sbox_mr0k)
    t_apk = time.time()
    all_shaders: dict[tuple[int, str], bytes] = {}
    apk_files, apk_sh_objs, apk_errs = scan_apk(all_shaders)
    apk_vs = sum(1 for _, k in all_shaders if k == "vs")
    apk_fs = sum(1 for _, k in all_shaders if k == "fs")
    print(
        f"[ext] base.apk done in {time.time() - t_apk:.2f}s: "
        f"files={apk_files}, sh_objs={apk_sh_objs}, errs={apk_errs}, "
        f"unique VS={apk_vs} FS={apk_fs} (total={len(all_shaders)})",
        flush=True,
    )

    # 2. Scan ALL .wmv files in parallel
    wmvs = sorted(str(p) for p in WMV_DIR.glob("*.wmv"))
    workers = min(os.cpu_count() or 8, 8)
    print(f"[ext] Scanning {len(wmvs)} WMV files with {workers} worker processes ...", flush=True)
    t_wmv = time.time()

    total_subs_ok = 0
    total_subs_err = 0
    total_wmv_sh_objs = 0
    total_wmv_blob_errs = 0
    wmv_err_details: list[str] = []
    done = 0

    with concurrent.futures.ProcessPoolExecutor(
        max_workers=workers,
        initializer=_init_worker,
        initargs=(rk, const_key, iv_table, sbox_mr0k),
    ) as ex:
        for bn, ok_c, err_c, sh_c, be_c, err_samples, part in ex.map(process_wmv, wmvs, chunksize=4):
            done += 1
            total_subs_ok += ok_c
            total_subs_err += err_c
            total_wmv_sh_objs += sh_c
            total_wmv_blob_errs += be_c
            if err_samples:
                wmv_err_details.append(f"{bn}: {err_samples}")
            for key, body in part.items():
                if key not in all_shaders:
                    all_shaders[key] = body
            if done % 50 == 0 or done == len(wmvs):
                el = time.time() - t_wmv
                rate = done / max(0.01, el)
                eta = (len(wmvs) - done) / max(0.01, rate)
                print(
                    f"[ext] WMV {done}/{len(wmvs)} ({100.0 * done / len(wmvs):.1f}%) "
                    f"subs_ok={total_subs_ok} subs_err={total_subs_err} "
                    f"sh_objs={total_wmv_sh_objs} unique={len(all_shaders)} "
                    f"ETA={eta:.1f}s",
                    flush=True,
                )

    # 3. Write all unique shaders to disk
    t_wr = time.time()
    vs_cnt = 0
    fs_cnt = 0
    for (h, kind), body in sorted(all_shaders.items()):
        if kind == "vs":
            vs_cnt += 1
        else:
            fs_cnt += 1
        out_path = OUT_DIR / f"sh_{h:016x}_{kind}.glsl"
        out_path.write_bytes(body)

    # 4. Verify against existing runtime-dumped shaders
    rt_total = 0
    rt_hit = 0
    rt_miss: list[str] = []
    if RUNTIME_DUMP_DIR.is_dir():
        for p in sorted(RUNTIME_DUMP_DIR.glob("sh_*.glsl")):
            m = re.match(r"sh_([0-9a-f]{16})_(vs|fs)\.glsl$", p.name)
            if not m:
                continue
            rt_total += 1
            raw = p.read_bytes()
            lines = raw.splitlines(True)
            idx0 = 0
            for i, ln in enumerate(lines):
                if ln.startswith((b"// type:", b"// hash:", b"// len:")):
                    idx0 = i + 1
                else:
                    break
            body = b"".join(lines[idx0:]).rstrip(b"\r\n")
            key = (fnv1a_64(body), m.group(2))
            if key in all_shaders:
                rt_hit += 1
            else:
                rt_miss.append(p.name)

    manifest = {
        "apk_files": apk_files,
        "apk_sh_objs": apk_sh_objs,
        "apk_errs": apk_errs,
        "wmv_files": len(wmvs),
        "wmv_subs_ok": total_subs_ok,
        "wmv_subs_err": total_subs_err,
        "wmv_sh_objs": total_wmv_sh_objs,
        "wmv_blob_errs": total_wmv_blob_errs,
        "unique_vs": vs_cnt,
        "unique_fs": fs_cnt,
        "unique_total": len(all_shaders),
        "runtime_dump_match": f"{rt_hit}/{rt_total}",
        "runtime_dump_unmatched": rt_miss,
        "wmv_err_samples": wmv_err_details[:20],
        "elapsed_sec": round(time.time() - t0, 2),
    }
    (OUT_DIR / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")

    print(
        f"[ext] Wrote {len(all_shaders)} files (VS={vs_cnt}, FS={fs_cnt}) in {time.time() - t_wr:.2f}s "
        f"-> {OUT_DIR}",
        flush=True,
    )
    print(
        f"[ext] Runtime dump match: {rt_hit}/{rt_total} "
        f"({100.0 * rt_hit / max(1, rt_total):.2f}%), unmatched={rt_miss}",
        flush=True,
    )
    if total_subs_err or total_wmv_blob_errs:
        print(
            f"[ext/WARN] subs_err={total_subs_err} blob_errs={total_wmv_blob_errs} "
            f"samples={wmv_err_details[:5]}",
            flush=True,
        )
    print(f"[ext] DONE in {time.time() - t0:.2f}s.", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
