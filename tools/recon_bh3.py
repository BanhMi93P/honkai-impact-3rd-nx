"""Deep binary, protection, DEX, and asset recon for Honkai Impact 3rd v7.0 APK."""
import json
import os
import re
import struct
import zipfile
from collections import Counter, defaultdict
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
from elftools.elf.elffile import ELFFile
import io

ROOT = Path(r"e:\!port\Honkai Impact 3rd")
APK_PATH = ROOT / "Honkai Impact_global_local_signed_1.0(1).apk"
RES_ZIP = ROOT / "Honkai Impact-2023-resources(1).zip"
TMP_DIR = ROOT / ".tmp"
TMP_DIR.mkdir(parents=True, exist_ok=True)

SYSCALL_NAMES = {
    17: "getcwd", 23: "dup", 24: "dup3", 25: "fcntl", 29: "ioctl",
    34: "mkdirat", 35: "unlinkat", 43: "statfs", 48: "faccessat",
    56: "openat", 57: "close", 59: "pipe2", 61: "getdents64",
    62: "lseek", 63: "read", 64: "write", 66: "writev",
    67: "pread64", 68: "pwrite64", 78: "readlinkat", 79: "newfstatat",
    80: "fstat", 93: "exit", 94: "exit_group", 96: "set_tid_address",
    98: "futex", 101: "nanosleep", 113: "clock_gettime", 114: "clock_getres",
    122: "sched_setaffinity", 123: "sched_getaffinity", 124: "sched_yield",
    129: "kill", 130: "tkill", 131: "tgkill", 134: "rt_sigaction",
    135: "rt_sigprocmask", 137: "rt_sigtimedwait", 139: "rt_sigreturn",
    160: "uname", 167: "prctl", 169: "gettimeofday", 172: "getpid",
    173: "getppid", 174: "getuid", 178: "gettid", 179: "sysinfo",
    214: "brk", 215: "munmap", 216: "mremap", 220: "clone",
    222: "mmap", 226: "mprotect", 227: "msync", 233: "madvise",
    240: "rt_tgsigqueueinfo", 260: "wait4", 261: "prlimit64",
    276: "renameat2", 278: "getrandom", 291: "statx",
}

md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
md.detail = True


def audit_elf(data: bytes, name: str, disasm_svc: bool = False):
    elf = ELFFile(io.BytesIO(data))
    hdr = elf.header
    info = {
        "name": name,
        "size": len(data),
        "e_entry": hex(hdr["e_entry"]),
        "e_flags": hex(hdr["e_flags"]),
        "loads": [],
        "tls": None,
        "needed": [],
        "init_array": [],
        "fini_array": [],
        "exports_count": 0,
        "exports_sample": [],
        "undef_count": 0,
        "undef": [],
        "svc_sites": [],
    }
    loads = []
    for seg in elf.iter_segments():
        p = seg.header
        if p["p_type"] == "PT_LOAD":
            loads.append({
                "flags": p["p_flags"],
                "offset": p["p_offset"],
                "vaddr": p["p_vaddr"],
                "filesz": p["p_filesz"],
                "memsz": p["p_memsz"],
                "align": p["p_align"],
            })
            info["loads"].append({
                "flags": ("R" if p["p_flags"] & 4 else "-") + ("W" if p["p_flags"] & 2 else "-") + ("X" if p["p_flags"] & 1 else "-"),
                "vaddr": hex(p["p_vaddr"]),
                "offset": hex(p["p_offset"]),
                "filesz": p["p_filesz"],
                "memsz": p["p_memsz"],
            })
        elif p["p_type"] == "PT_TLS":
            info["tls"] = {"filesz": p["p_filesz"], "memsz": p["p_memsz"], "align": p["p_align"]}

    def vaddr_to_off(va):
        for l in loads:
            if l["vaddr"] <= va < l["vaddr"] + l["filesz"]:
                return l["offset"] + (va - l["vaddr"])
        return None

    dyn = elf.get_section_by_name(".dynamic")
    init_va = init_sz = fini_va = fini_sz = 0
    if dyn:
        for tag in dyn.iter_tags():
            if tag.entry.d_tag == "DT_NEEDED":
                info["needed"].append(tag.needed)
            elif tag.entry.d_tag == "DT_INIT_ARRAY":
                init_va = tag.entry.d_ptr
            elif tag.entry.d_tag == "DT_INIT_ARRAYSZ":
                init_sz = tag.entry.d_val
            elif tag.entry.d_tag == "DT_FINI_ARRAY":
                fini_va = tag.entry.d_ptr
            elif tag.entry.d_tag == "DT_FINI_ARRAYSZ":
                fini_sz = tag.entry.d_val

    if init_va and init_sz:
        off = vaddr_to_off(init_va)
        if off is not None:
            cnt = init_sz // 8
            vals = struct.unpack_from(f"<{cnt}Q", data, off)
            info["init_array"] = [hex(v) for v in vals[:20]]
            info["init_array_count"] = cnt
    else:
        info["init_array_count"] = 0

    if fini_va and fini_sz:
        off = vaddr_to_off(fini_va)
        if off is not None:
            cnt = fini_sz // 8
            vals = struct.unpack_from(f"<{cnt}Q", data, off)
            info["fini_array"] = [hex(v) for v in vals[:10]]
            info["fini_array_count"] = cnt
    else:
        info["fini_array_count"] = 0

    dynsym = elf.get_section_by_name(".dynsym")
    if dynsym:
        exps = []
        undefs = []
        for sym in dynsym.iter_symbols():
            if not sym.name:
                continue
            if sym["st_shndx"] == "SHN_UNDEF":
                undefs.append(sym.name)
            elif sym["st_value"] != 0:
                exps.append((sym.name, sym["st_value"]))
        info["exports_count"] = len(exps)
        info["exports_sample"] = [f"{n}@{hex(v)}" for n, v in exps if any(k in n for k in ["JNI_", "ANative", "il2cpp", "unity", "Unity", "Ak", "cri", "CRI", "Py_", "Kq", "main", "init", "Init"])][:25]
        info["undef_count"] = len(undefs)
        info["undef"] = sorted(set(undefs))

    # SVC #0 scan
    for l in loads:
        if not (l["flags"] & 1):
            continue
        seg_bytes = data[l["offset"]:l["offset"] + l["filesz"]]
        pos = 0
        while True:
            pos = seg_bytes.find(b"\x01\x00\x00\xd4", pos)
            if pos == -1:
                break
            if (pos & 3) == 0:
                va = l["vaddr"] + pos
                entry = {"va": hex(va)}
                if disasm_svc:
                    start = max(0, pos - 24)
                    end = min(len(seg_bytes), pos + 16)
                    insns = list(md.disasm(seg_bytes[start:end], l["vaddr"] + start))
                    ctx = []
                    x8_val = None
                    for ins in insns:
                        ctx.append(f"{hex(ins.address)}: {ins.mnemonic} {ins.op_str}")
                        if ins.address < va and ins.mnemonic == "mov" and ins.op_str.startswith("x8, #"):
                            try:
                                x8_val = int(ins.op_str.split("#")[1], 0)
                            except Exception:
                                pass
                    entry["x8"] = x8_val
                    entry["syscall"] = SYSCALL_NAMES.get(x8_val, f"unknown({x8_val})") if x8_val is not None else "dynamic"
                    entry["ctx"] = ctx
                info["svc_sites"].append(entry)
            pos += 4

    # Check if executable segment starts look like normal code or encrypted high-entropy
    x_ent = []
    for l in loads:
        if l["flags"] & 1:
            sample = data[l["offset"]:l["offset"] + min(4096, l["filesz"])]
            nz = sum(1 for b in sample if b != 0)
            # Check ARM64 ret (c0 03 5f d6) or stp/mov density
            rets = sample.count(b"\xc0\x03\x5f\xd6")
            x_ent.append({"vaddr": hex(l["vaddr"]), "filesz": l["filesz"], "nonzero_pct": round(100.0 * nz / max(1, len(sample)), 1), "ret_in_4k": rets})
    info["exec_sanity"] = x_ent
    return info


def main():
    targets = [
        "libmain.so", "libunity.so", "libil2cpp.so", "libulua.so",
        "libanort.so", "libtersafe2.so", "libAkSoundEngine.so",
        "libcri_ware_unity.so", "libcri_mana_vpx.so", "libassetnativeplugin.so",
        "libMHYComboCrypto.so", "libastrolabe-crypto.so", "libenet.so",
        "libpython3.11.so", "libsqlite3_python.so", "libssl_python.so",
        "libcrypto_python.so", "libkqpatch.so",
    ]
    report = {"libs": {}, "undef_union": [], "dex_notes": {}}
    undef_by_lib = {}
    all_undef = set()

    with zipfile.ZipFile(APK_PATH, "r") as z:
        names = set(z.namelist())
        for t in targets:
            path = f"lib/arm64-v8a/{t}"
            if path not in names:
                continue
            print(f"[elf] Auditing {t}...")
            data = z.read(path)
            dis = t in ("libmain.so", "libunity.so", "libil2cpp.so", "libulua.so", "libanort.so", "libtersafe2.so")
            info = audit_elf(data, t, disasm_svc=dis)
            undef_by_lib[t] = info["undef"]
            all_undef.update(info["undef"])
            # Slim summary for report json
            info_slim = dict(info)
            info_slim["undef"] = []
            report["libs"][t] = info_slim

        # DEX audit: classes4.dex & classes.dex OverrideNativeActivity / UnityPlayer
        for dex_name in ("classes.dex", "classes2.dex", "classes3.dex", "classes4.dex", "classes5.dex"):
            if dex_name not in names:
                continue
            d = z.read(dex_name)
            strs = set(s.decode("ascii", "ignore") for s in re.findall(rb"[A-Za-z0-9_./:$;-]{5,}", d))
            hits = sorted(s for s in strs if any(k in s for k in [
                "OverrideNativeActivity", "loadLibrary", "server70", "BH70_",
                "query_dispatch", "KqPatch", "ServerRunner", "ResInstaller",
                "127.0.0.1", "8081", "16100", "BH3_PHONE", "run_server70",
                "server_entry", "miHoYo.bh3", "com/unity3d/player",
            ]))
            if hits:
                report["dex_notes"][dex_name] = hits[:120]

        # Check assets/bin/Data/globalgamemanagers for Graphics APIs & build info
        if "assets/bin/Data/globalgamemanagers" in names:
            ggm = z.read("assets/bin/Data/globalgamemanagers")
            report["ggm_size"] = len(ggm)
            # Extract ASCII product strings near start
            strs = [s.decode("ascii", "ignore") for s in re.findall(rb"[ -~]{4,60}", ggm[:8192])]
            report["ggm_head_strings"] = strs[:40]
            # Graphics API enum scan in Unity 2017 PlayerSettings
            report["ggm_gfx_tokens"] = {
                tok: (tok.encode() in ggm) for tok in ["OpenGLES2", "OpenGLES3", "Vulkan", "ASTC", "ETC2", "com.miHoYo"]
            }

        # Check server70 boot entry (search in classes4.dex / assets/chaquopy/app.imy)
        if "assets/chaquopy/app.imy" in names:
            app_imy = z.read("assets/chaquopy/app.imy")
            with zipfile.ZipFile(io.BytesIO(app_imy)) as iz:
                report["app_imy_files"] = iz.namelist()
                for n in iz.namelist():
                    if n.endswith(".py"):
                        report[f"app_imy_{n}"] = iz.read(n).decode("utf-8", "replace")[:2500]

    # Save full undef matrix & report
    (TMP_DIR / "undef_matrix.json").write_text(json.dumps(undef_by_lib, indent=2), encoding="utf-8")
    (TMP_DIR / "recon_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")

    print("\n=== SUMMARY: LIBS ===")
    for name, inf in report["libs"].items():
        svc_sum = Counter(s.get("syscall", "?") for s in inf["svc_sites"])
        top_svc = dict(svc_sum.most_common(8))
        print(f"  {name:24s} entry={inf['e_entry']:>10s} flags={inf['e_flags']:>4s} loads={len(inf['loads'])} init={inf['init_array_count']:4d} exp={inf['exports_count']:5d} und={inf['undef_count']:4d} svc={len(inf['svc_sites']):2d} {top_svc}")
        print(f"    exec_sanity={inf['exec_sanity']} init_head={inf['init_array'][:5]}")

    print(f"\n=== TOTAL UNIQUE UNDEF SYMBOLS: {len(all_undef)} ===")
    print(f"Saved: {TMP_DIR / 'recon_report.json'} & {TMP_DIR / 'undef_matrix.json'}")

    if "app_imy_files" in report:
        print("\n=== app.imy ===", report["app_imy_files"])
        for k, v in report.items():
            if k.startswith("app_imy_") and k != "app_imy_files":
                print(f"--- {k} ---\n{v}")


if __name__ == "__main__":
    main()
