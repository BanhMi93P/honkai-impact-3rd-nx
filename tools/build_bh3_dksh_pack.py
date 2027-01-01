"""Offline Honkai Impact 3rd v7.0 (GLES 3.00/3.10/3.20) -> GLSL 460 -> uam.exe DKPK v4 packer.

Matches the exact DKPK v4 binary layout expected by source/dkgles3/dk_shaders.c
(based on BanhMi93P/9dragons-nx/tools/build_9d_dksh_pack.py).

Automatically scans and pre-compiles GLSL ES 3.00 / 3.10 / 3.20 shaders from:
  1. switch/Honkai-Impact-3rd-nx/logs/shaders/        (exact runtime-dumped shaders, incl. libunity internal blits)
  2. switch/Honkai-Impact-3rd-nx/logs/dumped_shaders/ (<hash>.{vert,frag} from hf_log_dump_shader)
  3. .tmp/extracted_shaders/                          (bulk extraction from base.apk + all 333 .wmv files)
  4. temp/extracted_shaders/                          (legacy fallback if present)

Uses an incremental compiled-payload cache in .tmp/dksh_cache/ keyed by TRANSPILER_VER
so re-runs after fixing transpiler edge cases only recompile failed/new shaders.

Writes switch/Honkai-Impact-3rd-nx/shaders.dkpack using patched uam.exe (UAM_BANJO_FLAGS=0).
All temp files stay strictly inside e:/!port/Honkai Impact 3rd/.tmp/dksh_build/.
"""

import concurrent.futures
import glob
import hashlib
import os
import re
import struct
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path

ROOT = Path(r"e:\!port\Honkai Impact 3rd")
WORK_DIR = ROOT / ".tmp" / "dksh_build"
CACHE_DIR = ROOT / ".tmp" / "dksh_cache"
OUT_PACK = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "shaders.dkpack"
TRANSPILER_VER = "v1"

_PATCHED_UAM = ROOT / ".tmp" / "tools" / "uam.exe"
_FALLBACK_UAM = Path(r"C:\devkitPro\tools\bin\uam.exe")
UAM_EXE = str(_PATCHED_UAM if _PATCHED_UAM.exists() else _FALLBACK_UAM)
UAM_ENV = dict(os.environ)
UAM_ENV["UAM_BANJO_FLAGS"] = "0"
UAM_ENV["TEMP"] = str(WORK_DIR)
UAM_ENV["TMP"] = str(WORK_DIR)

# GL constants matching dk_gl_types.h / DKPK v3
GL_FLOAT = 0x1406
GL_FLOAT_VEC2 = 0x8B50
GL_FLOAT_VEC3 = 0x8B51
GL_FLOAT_VEC4 = 0x8B52
GL_INT = 0x1404
GL_INT_VEC2 = 0x8B53
GL_INT_VEC3 = 0x8B54
GL_INT_VEC4 = 0x8B55
GL_UNSIGNED_INT = 0x1405
GL_FLOAT_MAT3 = 0x8B5B
GL_FLOAT_MAT4 = 0x8B5C
GL_SAMPLER_2D = 0x8B5E
GL_SAMPLER_3D = 0x8B5F
GL_SAMPLER_CUBE = 0x8B60
GL_SAMPLER_2D_SHADOW = 0x8B62
GL_SAMPLER_2D_ARRAY = 0x8DC1
GL_SAMPLER_BUFFER = 0x8DC2

# (base_align, base_size, array_stride, gl_type) in std140
TYPE_INFO = {
    "float": (4, 4, 16, GL_FLOAT),
    "int": (4, 4, 16, GL_INT),
    "uint": (4, 4, 16, GL_UNSIGNED_INT),
    "bool": (4, 4, 16, GL_INT),
    "vec2": (8, 8, 16, GL_FLOAT_VEC2),
    "ivec2": (8, 8, 16, GL_INT_VEC2),
    "uvec2": (8, 8, 16, GL_INT_VEC2),
    "bvec2": (8, 8, 16, GL_INT_VEC2),
    "vec3": (16, 12, 16, GL_FLOAT_VEC3),
    "ivec3": (16, 12, 16, GL_INT_VEC3),
    "uvec3": (16, 12, 16, GL_INT_VEC3),
    "bvec3": (16, 12, 16, GL_INT_VEC3),
    "vec4": (16, 16, 16, GL_FLOAT_VEC4),
    "ivec4": (16, 16, 16, GL_INT_VEC4),
    "uvec4": (16, 16, 16, GL_INT_VEC4),
    "bvec4": (16, 16, 16, GL_INT_VEC4),
    "mat3": (16, 48, 48, GL_FLOAT_MAT3),
    "mat4": (16, 64, 64, GL_FLOAT_MAT4),
}

SAMPLER_TYPES = {
    "sampler2D": GL_SAMPLER_2D,
    "isampler2D": GL_SAMPLER_2D,
    "usampler2D": GL_SAMPLER_2D,
    "samplerExternalOES": GL_SAMPLER_2D,
    "samplerCube": GL_SAMPLER_CUBE,
    "samplerCubeShadow": GL_SAMPLER_CUBE,
    "sampler2DShadow": GL_SAMPLER_2D_SHADOW,
    "sampler3D": GL_SAMPLER_3D,
    "isampler3D": GL_SAMPLER_3D,
    "usampler3D": GL_SAMPLER_3D,
    "sampler2DArray": GL_SAMPLER_2D_ARRAY,
    "sampler2DArrayShadow": GL_SAMPLER_2D_ARRAY,
    "isampler2DArray": GL_SAMPLER_2D_ARRAY,
    "usampler2DArray": GL_SAMPLER_2D_ARRAY,
    "samplerBuffer": GL_SAMPLER_BUFFER,
    "isamplerBuffer": GL_SAMPLER_BUFFER,
    "usamplerBuffer": GL_SAMPLER_BUFFER,
}

# Deterministic varying locations shared between VS out and FS in (UE4 + Unity names)
CANONICAL_VARYING_LOC = {
    "out_TEXCOORD0": 2, "in_TEXCOORD0": 2, "TEXCOORD0": 2, "vs_TEXCOORD0": 2,
    "out_TEXCOORD1": 3, "in_TEXCOORD1": 3, "TEXCOORD1": 3, "vs_TEXCOORD1": 3,
    "out_TEXCOORD2": 4, "in_TEXCOORD2": 4, "TEXCOORD2": 4, "vs_TEXCOORD2": 4,
    "out_TEXCOORD3": 5, "in_TEXCOORD3": 5, "TEXCOORD3": 5, "vs_TEXCOORD3": 5,
    "out_TEXCOORD4": 6, "in_TEXCOORD4": 6, "TEXCOORD4": 6, "vs_TEXCOORD4": 6,
    "out_TEXCOORD5": 7, "in_TEXCOORD5": 7, "TEXCOORD5": 7, "vs_TEXCOORD5": 7,
    "out_TEXCOORD6": 8, "in_TEXCOORD6": 8, "TEXCOORD6": 8, "vs_TEXCOORD6": 8,
    "out_TEXCOORD7": 9, "in_TEXCOORD7": 9, "TEXCOORD7": 9, "vs_TEXCOORD7": 9,
    "out_TEXCOORD8": 10, "in_TEXCOORD8": 10, "TEXCOORD8": 10, "vs_TEXCOORD8": 10,
    "out_TEXCOORD9": 11, "in_TEXCOORD9": 11, "TEXCOORD9": 11, "vs_TEXCOORD9": 11,
    "out_COLOR0": 0, "in_COLOR0": 0, "vs_COLOR0": 0,
    "out_COLOR1": 1, "in_COLOR1": 1, "vs_COLOR1": 1,
}


def align_up(v: int, a: int) -> int:
    return (v + a - 1) & ~(a - 1)


def fnv1a_64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def varying_loc(name: str, used: set) -> int:
    if name in CANONICAL_VARYING_LOC and CANONICAL_VARYING_LOC[name] not in used:
        loc = CANONICAL_VARYING_LOC[name]
        used.add(loc)
        return loc
    # Match UE4 out_VARx / in_VARx / TEXCOORDn by stripping prefix
    base = re.sub(r"^(?:in_|out_|vs_|ps_)", "", name)
    h = int(hashlib.md5(base.encode("utf-8")).hexdigest()[:4], 16)
    loc = 12 + (h % 20)
    for _ in range(32):
        if loc not in used:
            used.add(loc)
            return loc
        loc = (loc + 1) % 32
    return 0


def parse_std140_block(body: str, block_idx: int):
    members = []
    offset = 0
    for raw_ln in body.splitlines():
        ln = re.sub(r"//.*", "", raw_ln).strip()
        if not ln or ln.startswith("#"):
            continue
        m = re.match(
            r"(?:(?:highp|mediump|lowp)\s+)?([A-Za-z_]\w*)\s+([A-Za-z_]\w*)(?:\s*\[\s*(\d+)\s*\])?\s*;",
            ln,
        )
        if not m:
            continue
        tname, mname, arr_s = m.groups()
        if tname not in TYPE_INFO:
            continue
        ba, bsz, astr, glt = TYPE_INFO[tname]
        cnt = int(arr_s) if arr_s else 1
        if arr_s is not None:
            ba = max(ba, 16)
            stride = align_up(astr, 16)
            offset = align_up(offset, ba)
            members.append((mname, block_idx, offset, cnt, stride, glt))
            offset += stride * cnt
        else:
            offset = align_up(offset, ba)
            members.append((mname, block_idx, offset, 1, bsz, glt))
            offset += bsz
    return members, align_up(offset, 16)


def transpile_ue4_glsl(src: str, is_vs: bool):
    """Transpile UE4.25 GLSL ES 3.00/3.10/3.20 into uam-compatible GLSL 460."""
    # Remove CR and normalize externalOES samplers
    src = src.replace("\r\n", "\n").replace("\r", "\n")
    src = re.sub(r"\bsamplerExternalOES\b", "sampler2D", src)

    # Expand simple object-like I/O macros (e.g. Unity internal blit shaders:
    # ATTRIBUTE_IN -> in, VARYING_IN -> in, VARYING_OUT -> out, DECLARE_FRAG_COLOR -> out vec4 fragColor)
    io_macros = {}
    for raw_ln in src.splitlines():
        md = re.match(r"^\s*#define\s+([A-Za-z_]\w*)\s+(.+?)\s*$", raw_ln)
        if not md:
            continue
        mname, mval = md.groups()
        mv = mval.strip()
        if mname in ("ATTRIBUTE_IN", "VARYING_IN", "VARYING_OUT", "DECLARE_FRAG_COLOR") or mv in ("in", "out", "attribute", "varying") or re.match(r"^out\s+(?:(?:highp|mediump|lowp)\s+)?vec4\b", mv):
            io_macros[mname] = mv
    if io_macros:
        # Sort longest name first to avoid partial matches
        keys = sorted(io_macros.keys(), key=len, reverse=True)
        pat = re.compile(r"\b(" + "|".join(re.escape(k) for k in keys) + r")\b")
        expanded_lines = []
        for raw_ln in src.splitlines():
            if raw_ln.lstrip().startswith("#"):
                expanded_lines.append(raw_ln)
            else:
                expanded_lines.append(pat.sub(lambda m: io_macros[m.group(1)], raw_ln))
        src = "\n".join(expanded_lines)

    # First pass: collect bare uniforms & named UBO blocks
    lines = src.splitlines()
    out_header = ["#version 460"]
    out_body = []

    attribs = []
    uniforms = []
    samplers = []
    ubo_blocks = []
    ubo_members = []

    bare_ubo_decls = []
    bare_offset = 0
    used_attrib_locs = set()
    used_var_locs = set()
    used_fs_out_locs = set()
    next_sampler_bind = 0
    used_sampler_binds = set()
    sampler_name_to_bind = {}
    next_ubo_slot = 1  # slot 0 reserved for _DK_UBO (bare uniforms / pu_h, vu_h, etc.)

    i = 0
    while i < len(lines):
        raw = lines[i]
        stripped = raw.strip()

        # Skip ES version / precision / unsupported ES extensions
        if stripped.startswith("#version"):
            i += 1
            continue
        if re.match(r"^precision\s+(?:highp|mediump|lowp)\s+", stripped):
            i += 1
            continue
        if stripped.startswith("#extension"):
            if any(x in stripped for x in (
                "GL_OES_EGL_image_external",
                "GL_EXT_shader_io_blocks",
                "GL_OES_standard_derivatives",
                "GL_EXT_gpu_shader5",
                "GL_EXT_texture_buffer",
                "GL_OES_texture_buffer",
                "GL_EXT_draw_buffers",
            )):
                i += 1
                continue
            out_header.append(stripped)
            i += 1
            continue

        # Named UBO block: [layout(...)] uniform Name { ... } [inst];
        m_ubo = re.match(
            r"^(?:layout\s*\(([^)]*)\)\s*)?uniform\s+([A-Za-z_]\w*)\s*\{(.*)$",
            stripped,
        )
        if m_ubo:
            layout_s, bname, rest = m_ubo.groups()
            block_buf = [rest]
            while "}" not in block_buf[-1] and i + 1 < len(lines):
                i += 1
                block_buf.append(lines[i])
            joined = "\n".join(block_buf)
            brace_end = joined.find("}")
            inner = joined[:brace_end]
            tail = joined[brace_end + 1:].strip()
            inst_m = re.match(r"^([A-Za-z_]\w*)?\s*;", tail)
            inst_name = inst_m.group(1) if (inst_m and inst_m.group(1)) else ""

            m_bind = re.search(r"binding\s*=\s*(\d+)", layout_s or "")
            gl_bind = int(m_bind.group(1)) if m_bind else (next_ubo_slot - 1)
            dk_slot = next_ubo_slot
            if dk_slot <= 15:
                next_ubo_slot += 1
                mems, bsz = parse_std140_block(inner, len(ubo_blocks))
                ubo_blocks.append((bname, dk_slot, gl_bind, bsz))
                ubo_members.extend(mems)
                cleaned_inner = re.sub(r"\b(?:highp|mediump|lowp)\s+", "", inner)
                inst_sfx = f" {inst_name}" if inst_name else ""
                out_body.append(f"layout(std140, binding = {dk_slot}) uniform {bname} {{\n{cleaned_inner}\n}}{inst_sfx};")
            i += 1
            continue

        # Bare uniform declaration (samplers or scalars/vectors/arrays like pu_h[N], vu_h[N])
        m_u = re.match(
            r"^(?:layout\s*\(([^)]*)\)\s*)?uniform\s+(?:(?:highp|mediump|lowp)\s+)?([A-Za-z_]\w*)\s+([A-Za-z_]\w*)(?:\s*\[\s*(\d+)\s*\])?\s*;",
            stripped,
        )
        if m_u:
            layout_s, utype, uname, arr_s = m_u.groups()
            cnt = int(arr_s) if arr_s else 1
            if utype in SAMPLER_TYPES:
                if uname in sampler_name_to_bind:
                    bind = sampler_name_to_bind[uname]
                else:
                    m_sn = re.match(r"^(?:ps|vs)(\d+)$", uname)
                    if m_sn and int(m_sn.group(1)) < 32 and int(m_sn.group(1)) not in used_sampler_binds:
                        bind = int(m_sn.group(1))
                    else:
                        while next_sampler_bind in used_sampler_binds:
                            next_sampler_bind += 1
                        bind = next_sampler_bind
                    used_sampler_binds.add(bind)
                    sampler_name_to_bind[uname] = bind
                    samplers.append((uname, bind, SAMPLER_TYPES[utype]))
                out_body.append(f"layout(binding = {bind}) uniform {utype} {uname};")
            elif utype in TYPE_INFO:
                ba, bsz, astr, glt = TYPE_INFO[utype]
                if arr_s is not None:
                    ba = max(ba, 16)
                    stride = align_up(astr, 16)
                    bare_offset = align_up(bare_offset, ba)
                    uniforms.append((uname, bare_offset, cnt, stride, glt))
                    bare_ubo_decls.append(f"    {utype} {uname}[{cnt}];")
                    bare_offset += stride * cnt
                else:
                    bare_offset = align_up(bare_offset, ba)
                    uniforms.append((uname, bare_offset, 1, bsz, glt))
                    bare_ubo_decls.append(f"    {utype} {uname};")
                    bare_offset += bsz
            i += 1
            continue

        # Input / Output qualifiers
        m_io = re.match(
            r"^(?:layout\s*\(([^)]*)\)\s*)?((?:(?:flat|smooth|noperspective|centroid)\s+)*)(in|out)\s+(?:(?:highp|mediump|lowp)\s+)?([A-Za-z_]\w*)\s+([A-Za-z_]\w*)(\s*\[\s*\d+\s*\])?\s*;",
            stripped,
        )
        if m_io:
            layout_s, interp, qual, vtype, vname, arr_s = m_io.groups()
            arr_s = arr_s or ""
            m_loc = re.search(r"location\s*=\s*(\d+)", layout_s or "")
            exp_loc = int(m_loc.group(1)) if m_loc else None

            if is_vs and qual == "in":
                if exp_loc is not None:
                    loc = exp_loc
                else:
                    m_att = re.search(r"(\d+)$", vname)
                    loc = int(m_att.group(1)) if m_att else len(used_attrib_locs)
                    while loc in used_attrib_locs:
                        loc += 1
                used_attrib_locs.add(loc)
                glt = TYPE_INFO.get(vtype, (0, 0, 0, GL_FLOAT_VEC4))[3]
                attribs.append((vname, loc, glt))
                out_body.append(f"layout(location = {loc}) in {vtype} {vname}{arr_s};")
            elif (not is_vs) and qual == "out":
                if exp_loc is not None:
                    loc = exp_loc
                else:
                    m_rt = re.search(r"(\d+)$", vname)
                    loc = int(m_rt.group(1)) if m_rt else 0
                    while loc in used_fs_out_locs:
                        loc += 1
                used_fs_out_locs.add(loc)
                out_body.append(f"layout(location = {loc}) {interp}out {vtype} {vname}{arr_s};")
            else:
                loc = exp_loc if exp_loc is not None else varying_loc(vname, used_var_locs)
                used_var_locs.add(loc)
                out_body.append(f"layout(location = {loc}) {interp}{qual} {vtype} {vname}{arr_s};")
            i += 1
            continue

        # Strip inline precision qualifiers everywhere else
        out_body.append(re.sub(r"\b(?:highp|mediump|lowp)\s+", "", raw))
        i += 1

    ubo_size = align_up(bare_offset, 16) if bare_ubo_decls else 0
    if bare_ubo_decls:
        dk_ubo = "layout(std140, binding = 0) uniform _DK_UBO {\n" + "\n".join(bare_ubo_decls) + "\n};"
        out_header.append(dk_ubo)

    final_src = "\n".join(out_header) + "\n" + "\n".join(out_body) + "\n"
    return final_src, attribs, uniforms, samplers, ubo_blocks, ubo_members, ubo_size


def patch_dksh_dfdy_cb1(dksh: bytes) -> bytes:
    """Patch uam's zero cb1 (c[1][0x0] = 0.0f) to 1.0f for OriginLowerLeft dFdy()."""
    if len(dksh) < 24 or dksh[:4] != b"DKSH":
        return dksh
    _, _, ctrl_sz, _, prog_off, num_progs = struct.unpack_from("<4sIIIII", dksh, 0)
    if num_progs < 1 or prog_off + 24 > len(dksh):
        return dksh
    _, _, _, cb1_off, cb1_sz, _ = struct.unpack_from("<IIIIII", dksh, prog_off)
    abs_off = ctrl_sz + cb1_off
    if cb1_sz >= 4 and abs_off + cb1_sz <= len(dksh) and dksh[abs_off:abs_off + cb1_sz] == b"\x00" * cb1_sz:
        buf = bytearray(dksh)
        struct.pack_into("<f", buf, abs_off, 1.0)
        return bytes(buf)
    return dksh


def compile_one(args):
    h, kind, raw_bytes, tag = args
    cache_path = CACHE_DIR / f"{TRANSPILER_VER}_{h:016x}_{kind}.v4bin"
    if cache_path.exists():
        try:
            return (h, kind, cache_path.read_bytes(), None, True)
        except OSError:
            pass

    is_vs = kind == "vs"
    stage_flag = "vert" if is_vs else "frag"
    try:
        src = raw_bytes.decode("utf-8", "replace")
        gl460, attribs, uniforms, samplers, ubo_blocks, ubo_members, ubo_size = transpile_ue4_glsl(src, is_vs)
    except Exception as ex:
        return (h, kind, None, f"transpile_exc: {ex}", False)

    in_path = WORK_DIR / f"{h:016x}_{kind}.glsl"
    out_path = WORK_DIR / f"{h:016x}_{kind}.dksh"
    meta = (attribs, uniforms, samplers, ubo_blocks, ubo_members, ubo_size)
    try:
        in_path.write_text(gl460, encoding="utf-8", newline="\n")
        r = subprocess.run(
            [UAM_EXE, "-s", stage_flag, "-o", str(out_path), str(in_path)],
            capture_output=True, text=True, timeout=20, env=UAM_ENV,
        )
        if r.returncode != 0 or not out_path.exists():
            err = (r.stderr or r.stdout or "unknown").strip().splitlines()
            return (h, kind, None, (err[-1] if err else "unknown")[:120], False)
        dksh = patch_dksh_dfdy_cb1(out_path.read_bytes())
        payload = encode_v4_payload(dksh, meta)
        try:
            cache_path.write_bytes(payload)
        except OSError:
            pass
        return (h, kind, payload, None, False)
    except Exception as ex:
        return (h, kind, None, f"uam_exc: {ex}", False)
    finally:
        try:
            in_path.unlink(missing_ok=True)
        except OSError:
            pass
        try:
            out_path.unlink(missing_ok=True)
        except OSError:
            pass


def build_fallback_shaders():
    vs_src = (
        "#version 460\n"
        "layout(location = 0) in vec4 in_POSITION0;\n"
        "void main() {\n"
        "    gl_Position = in_POSITION0;\n"
        "}\n"
    )
    # Do NOT read layout(location = 0) (which holds var_TEXCOORD10 world normals
    # in real UE4 VS -> rainbow/primary-color bugs!) and do NOT output #FF00FF.
    # Alpha = 0 hides uncached alpha-blended VFX/particle quads cleanly.
    fs_src = (
        "#version 460\n"
        "layout(location = 0) out vec4 SV_Target0;\n"
        "void main() {\n"
        "    SV_Target0 = vec4(0.32, 0.35, 0.40, 0.0);\n"
        "}\n"
    )
    results = []
    for h, stage, sflag, text in ((0, 0, "vert", vs_src), (1, 4, "frag", fs_src)):
        ip = WORK_DIR / f"fallback_{sflag}.glsl"
        op = WORK_DIR / f"fallback_{sflag}.dksh"
        ip.write_text(text, encoding="utf-8", newline="\n")
        r = subprocess.run([UAM_EXE, "-s", sflag, "-o", str(op), str(ip)], capture_output=True, text=True, env=UAM_ENV)
        if r.returncode != 0:
            raise RuntimeError(f"fallback {sflag} compile failed: {r.stderr}")
        dksh = op.read_bytes()
        ip.unlink(missing_ok=True)
        op.unlink(missing_ok=True)
        attribs = [("in_POSITION0", 0, GL_FLOAT_VEC4)] if stage == 0 else []
        results.append((h, stage, dksh, (attribs, [], [], [], [], 0)))
    return results


def pack_cstr(s: str) -> bytes:
    b = s.encode("utf-8", "replace")[:63]
    return bytes([len(b)]) + b


def encode_v4_payload(dksh: bytes, meta) -> bytes:
    attribs, uniforms, samplers, ubo_blocks, ubo_members, ubo_size = meta
    attribs = attribs[:16]
    uniforms = uniforms[:128]
    samplers = samplers[:32]
    ubo_blocks = ubo_blocks[:15]
    ubo_members = ubo_members[:128]
    buf = bytearray()
    buf.extend(struct.pack(
        "<IIHHHHHH",
        ubo_size, len(dksh),
        len(attribs), len(uniforms), len(samplers),
        len(ubo_blocks), len(ubo_members), 0,
    ))
    for nm, loc, glt in attribs:
        buf.extend(pack_cstr(nm))
        buf.extend(struct.pack("<II", loc, glt))
    for nm, off, cnt, st, glt in uniforms:
        buf.extend(pack_cstr(nm))
        buf.extend(struct.pack("<IIII", off, cnt, st, glt))
    for nm, b, glt in samplers:
        buf.extend(pack_cstr(nm))
        buf.extend(struct.pack("<II", b, glt))
    for nm, dk_slot, gl_bind, bsz in ubo_blocks:
        buf.extend(pack_cstr(nm))
        buf.extend(struct.pack("<III", dk_slot, gl_bind, bsz))
    for nm, bidx, off, cnt, st, glt in ubo_members:
        buf.extend(pack_cstr(nm))
        buf.extend(struct.pack("<IIIII", bidx, off, cnt, st, glt))
    pad = (8 - (len(buf) % 8)) % 8
    if pad:
        buf.extend(b"\x00" * pad)
    buf.extend(dksh)
    return bytes(buf)


def strip_dump_header(raw: bytes) -> bytes:
    lines = raw.splitlines(True)
    idx = 0
    for i, ln in enumerate(lines):
        if ln.startswith((b"// type:", b"// hash:", b"// len:")):
            idx = i + 1
        else:
            break
    return b"".join(lines[idx:])


def canonical_shader_hash(raw: bytes) -> int:
    ee = raw.find(b"// end extensions")
    if ee != -1:
        body = raw[ee:].rstrip(b"\r\n")
        return fnv1a_64(body)
    return fnv1a_64(raw.rstrip(b"\r\n"))


def collect_shaders() -> dict:
    variants = {}
    # Priority order: runtime-dumped shaders first (exact game-emitted GLSL prefixes preserved),
    # then bulk-extracted GLSL shaders from base.apk + all 333 StreamingAsb/android/*.wmv files.
    scan_dirs = [
        ROOT / "switch" / "Honkai-Impact-3rd-nx" / "logs" / "shaders",
        ROOT / "switch" / "Honkai-Impact-3rd-nx" / "logs" / "dumped_shaders",
        ROOT / ".tmp" / "extracted_shaders",
        ROOT / "temp" / "extracted_shaders",
    ]
    for d in scan_dirs:
        if not d.is_dir():
            continue
        before = len(variants)
        for p in sorted(d.rglob("*")):
            if not p.is_file():
                continue
            ext = p.suffix.lower()
            bn = p.name
            m_sh = re.match(r"sh_([0-9a-fA-F]{16})_(vs|fs)\.glsl$", bn)
            if m_sh:
                kind = m_sh.group(2)
                body = strip_dump_header(p.read_bytes())
                h_canon = canonical_shader_hash(body)
                variants.setdefault((h_canon, kind), (body, f"{d.name}/{bn}"))
                continue
            if ext in (".vert", ".vs"):
                kind = "vs"
            elif ext in (".frag", ".fs"):
                kind = "fs"
            else:
                continue
            body = strip_dump_header(p.read_bytes())
            if b"void main" not in body:
                continue
            h_canon = canonical_shader_hash(body)
            variants.setdefault((h_canon, kind), (body, f"{d.name}/{bn}"))
        added = len(variants) - before
        print(f"[dkpk] Scanned {d}: +{added} unique (running total={len(variants)})", flush=True)
    # Also scan direct sh_*.glsl dumps placed directly in logs/ (non-recursive)
    logs_root = ROOT / "switch" / "Honkai-Impact-3rd-nx" / "logs"
    if logs_root.is_dir():
        before = len(variants)
        for p in sorted(logs_root.glob("sh_*.glsl")):
            if not p.is_file():
                continue
            m_sh = re.match(r"sh_([0-9a-fA-F]{16})_(vs|fs)\.glsl$", p.name)
            if not m_sh:
                continue
            kind = m_sh.group(2)
            body = strip_dump_header(p.read_bytes())
            h_canon = canonical_shader_hash(body)
            variants.setdefault((h_canon, kind), (body, f"{logs_root.name}/{p.name}"))
        added = len(variants) - before
        if added:
            print(f"[dkpk] Scanned {logs_root} (direct sh_*.glsl): +{added} unique (running total={len(variants)})", flush=True)
    return variants


def main() -> int:
    t0 = time.time()
    if not os.path.exists(UAM_EXE):
        print(f"ERROR: uam.exe not found at {UAM_EXE}", file=sys.stderr)
        return 1
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    print(f"[dkpk] Using uam.exe: {UAM_EXE} (UAM_BANJO_FLAGS=0, transpiler={TRANSPILER_VER})", flush=True)
    variants = collect_shaders()

    fallbacks = build_fallback_shaders()
    tasks = [(h, k, raw, tag) for (h, k), (raw, tag) in sorted(variants.items())]
    # Preserve previously-compiled cached shaders (e.g. libunity internal blit shaders
    # previously dumped to logs/shaders/ even if logs/shaders/ was later cleared).
    extra_cached = []
    prefix = f"{TRANSPILER_VER}_"
    for cp in sorted(CACHE_DIR.glob(f"{prefix}*.v4bin")):
        m_c = re.match(rf"^{re.escape(TRANSPILER_VER)}_([0-9a-fA-F]{{16}})_(vs|fs)\.v4bin$", cp.name)
        if not m_c:
            continue
        ch = int(m_c.group(1), 16)
        ck = m_c.group(2)
        if (ch, ck) not in variants:
            extra_cached.append((ch, ck, cp))
    max_entries = len(fallbacks) + len(tasks) + len(extra_cached)
    index_off = 32
    payload_base = index_off + max_entries * 24

    tmp_pack = WORK_DIR / "shaders.dkpack.building"
    OUT_PACK.parent.mkdir(parents=True, exist_ok=True)

    idx_records = []
    ok_cnt = 0
    cache_hits = 0
    fail_cnt = 0
    fail_reasons = Counter()
    fail_samples = {}
    workers = min(os.cpu_count() or 8, 12)
    t_comp = time.time()

    with open(tmp_pack, "wb") as f:
        f.write(b"\x00" * payload_base)
        # Write fallback shaders first
        for h, stage, dksh, meta in fallbacks:
            payload = encode_v4_payload(dksh, meta)
            poff = f.tell()
            f.write(payload)
            idx_records.append((h, poff, len(payload), stage))

        # Stream-compile all unique shaders and write directly to disk (low RAM!)
        done = 0
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
            for h, kind, payload, err, from_cache in ex.map(compile_one, tasks, chunksize=16):
                done += 1
                if payload is not None:
                    stage = 0 if kind == "vs" else 4
                    poff = f.tell()
                    f.write(payload)
                    idx_records.append((h, poff, len(payload), stage))
                    ok_cnt += 1
                    if from_cache:
                        cache_hits += 1
                else:
                    fail_cnt += 1
                    rkey = (err or "unknown")[:100]
                    fail_reasons[rkey] += 1
                    fail_samples.setdefault(rkey, f"sh_{h:016x}_{kind}.glsl")
                if done % 2500 == 0 or done == len(tasks):
                    el = time.time() - t_comp
                    rate = done / max(0.01, el)
                    eta = (len(tasks) - done) / max(0.01, rate)
                    print(f"[dkpk] Progress {done}/{len(tasks)} ({100.0 * done / len(tasks):.1f}%) "
                          f"OK={ok_cnt} (cached={cache_hits}) FAIL={fail_cnt} rate={rate:.1f}/s ETA={eta/60:.1f}m", flush=True)

        # Append preserved cached shaders not present in current scan dirs
        for ch, ck, cp in extra_cached:
            payload = cp.read_bytes()
            stage = 0 if ck == "vs" else 4
            poff = f.tell()
            f.write(payload)
            idx_records.append((ch, poff, len(payload), stage))
            ok_cnt += 1
            cache_hits += 1
        if extra_cached:
            print(f"[dkpk] Preserved {len(extra_cached)} cached shader(s) not in scan dirs "
                  f"(e.g. libunity internal blits).", flush=True)

        # Write DKPK v4 header + compact index table at offset 0
        f.seek(0)
        f.write(struct.pack("<4sIIIQQ", b"DKPK", 4, len(idx_records), 0, index_off, payload_base))
        for h, poff, psz, stage in idx_records:
            f.write(struct.pack("<QQIB3x", h, poff, psz, stage))

    # Atomic replace into switch/Honkai-Impact-3rd-nx/shaders.dkpack
    if OUT_PACK.exists():
        OUT_PACK.unlink()
    tmp_pack.rename(OUT_PACK)

    sz = OUT_PACK.stat().st_size
    with open(OUT_PACK, "rb") as vf:
        magic, ver, cnt, _, ioff, pbase = struct.unpack("<4sIIIQQ", vf.read(32))
    assert magic == b"DKPK" and ver == 4 and cnt == len(idx_records) and ioff == 32, "DKPK v4 verify failed!"
    print(f"[dkpk] Compiled: OK={ok_cnt} (cached={cache_hits}) FAIL={fail_cnt} ({100.0 * ok_cnt / max(1, ok_cnt + fail_cnt):.2f}%)", flush=True)
    for r, c in fail_reasons.most_common(20):
        print(f"  {c:4d}x  {r}  (e.g. {fail_samples.get(r, '')})", flush=True)
    print(f"[dkpk] DONE in {(time.time() - t0)/60:.2f}m -> {OUT_PACK} "
          f"({sz / (1024*1024):.2f} MB, {cnt} entries, magic={magic.decode()} v{ver}, "
          f"index={cnt*24/(1024*1024):.2f} MB)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
