"""Scan Texture2D formats in APK assets/bin/Data and resources ZIP .wmv bundles."""
import io
import json
import struct
import zipfile
from collections import Counter
from pathlib import Path
import UnityPy

ROOT = Path(r"e:\!port\Honkai Impact 3rd")
APK_PATH = ROOT / "Honkai Impact_global_local_signed_1.0(1).apk"
RES_ZIP = ROOT / "Honkai Impact-2023-resources(1).zip"
TMP_DIR = ROOT / ".tmp"

TEX_FMT_NAME = {
    1: "Alpha8", 2: "ARGB4444", 3: "RGB24", 4: "RGBA32", 5: "ARGB32",
    7: "RGB565", 9: "R16", 10: "DXT1", 12: "DXT5", 13: "RGBA4444",
    14: "BGRA32", 15: "RHalf", 16: "RGHalf", 17: "RGBAHalf",
    18: "RFloat", 19: "RGFloat", 20: "RGBAFloat",
    25: "BC7", 28: "DXT1Crunched", 29: "DXT5Crunched",
    34: "ETC_RGB4", 41: "EAC_R", 43: "EAC_RG", 45: "ETC2_RGB",
    46: "ETC2_RGBA1", 47: "ETC2_RGBA8",
    48: "ASTC_RGB_4x4", 49: "ASTC_RGB_5x5", 50: "ASTC_RGB_6x6",
    51: "ASTC_RGB_8x8", 52: "ASTC_RGB_10x10", 53: "ASTC_RGB_12x12",
    54: "ASTC_RGBA_4x4", 55: "ASTC_RGBA_5x5", 56: "ASTC_RGBA_6x6",
    57: "ASTC_RGBA_8x8", 58: "ASTC_RGBA_10x10", 59: "ASTC_RGBA_12x12",
    60: "ETC_RGB4_3DS", 64: "ETC_RGB4Crunched", 65: "ETC2_RGBA8Crunched",
}


def scan_unity_bytes(data: bytes, fmt_counts: Counter, shader_names: set, errors: list, label: str):
    try:
        env = UnityPy.load(data)
        for obj in env.objects:
            t = obj.type.name
            if t == "Texture2D":
                raw = obj.read()
                fmt = int(getattr(raw, "m_TextureFormat", -1))
                name = TEX_FMT_NAME.get(fmt, f"FMT_{fmt}")
                fmt_counts[name] += 1
            elif t == "Shader":
                raw = obj.read()
                sn = getattr(raw, "m_Name", "") or ""
                if not sn:
                    pf = getattr(raw, "m_ParsedForm", None)
                    sn = getattr(pf, "m_Name", "") if pf else ""
                if sn:
                    shader_names.add(sn)
    except Exception as e:
        errors.append(f"{label}: {type(e).__name__}: {e}")


def main():
    apk_fmts = Counter()
    apk_shaders = set()
    apk_errs = []
    print("[tex] Scanning APK assets/bin/Data (top 120 largest files)...")
    with zipfile.ZipFile(APK_PATH, "r") as z:
        data_files = [i for i in z.infolist() if i.filename.startswith("assets/bin/Data/") and not i.filename.endswith((".config", ".xml", ".dat"))]
        data_files.sort(key=lambda x: -x.file_size)
        for info in data_files[:80]:
            scan_unity_bytes(z.read(info.filename), apk_fmts, apk_shaders, apk_errs, info.filename)
        # Also test globalgamemanagers for PlayerSettings graphics APIs
        if "assets/bin/Data/globalgamemanagers" in z.namelist():
            ggm = z.read("assets/bin/Data/globalgamemanagers")
            env = UnityPy.load(ggm)
            for obj in env.objects:
                if obj.type.name == "PlayerSettings":
                    try:
                        d = obj.read_typetree()
                        print("[PlayerSettings] productName:", d.get("productName"),
                              "bundleVersion:", d.get("bundleVersion"),
                              "graphicsAPIs:", d.get("m_BuildTargetGraphicsAPIs"),
                              "colorSpace:", d.get("m_ActiveColorSpace"),
                              "androidMinSdk:", d.get("AndroidMinSdkVersion"))
                    except Exception as e:
                        print("[PlayerSettings] typetree err:", e)

    print(f"[tex] APK Texture2D formats ({sum(apk_fmts.values())} total): {dict(apk_fmts.most_common())}")
    print(f"[tex] APK Shaders found: {len(apk_shaders)} (sample: {sorted(apk_shaders)[:10]})")
    if apk_errs:
        print(f"[tex] APK parse errors ({len(apk_errs)}): {apk_errs[:5]}")

    # Check raw header of resources ZIP .wmv (UnityFS xor/obfuscation check)
    wmv_fmts = Counter()
    wmv_shaders = set()
    wmv_errs = []
    wmv_hdrs = []
    with zipfile.ZipFile(RES_ZIP, "r") as z:
        wmvs = [i for i in z.infolist() if i.filename.startswith("StreamingAsb/android/") and i.filename.endswith(".wmv")]
        wmvs.sort(key=lambda x: x.file_size)
        print(f"\n[tex] Total .wmv in resources ZIP: {len(wmvs)}")
        # Inspect header of first 5 and try UnityPy on 15 samples
        samples = wmvs[:5] + wmvs[len(wmvs)//2:len(wmvs)//2+5] + wmvs[-5:]
        for info in samples:
            d = z.read(info.filename)
            wmv_hdrs.append((info.filename.split("/")[-1], info.file_size, d[:32].hex()))
            scan_unity_bytes(d, wmv_fmts, wmv_shaders, wmv_errs, info.filename)
        # Also test Data/data/*.unity3d (10 samples)
        u3ds = [i for i in z.infolist() if i.filename.startswith("Data/data/") and i.filename.endswith(".unity3d")]
        u3d_fmts = Counter()
        u3d_shaders = set()
        u3d_errs = []
        for info in sorted(u3ds, key=lambda x: -x.file_size)[:10]:
            scan_unity_bytes(z.read(info.filename), u3d_fmts, u3d_shaders, u3d_errs, info.filename)

    print(f"[tex] Sample WMV headers: {wmv_hdrs[:5]}")
    print(f"[tex] WMV Texture2D formats ({sum(wmv_fmts.values())} total): {dict(wmv_fmts.most_common())}")
    print(f"[tex] WMV Shaders found: {len(wmv_shaders)}")
    if wmv_errs:
        print(f"[tex] WMV parse errors ({len(wmv_errs)}): {wmv_errs[:5]}")
    print(f"[tex] Data/data/*.unity3d Texture2D formats ({sum(u3d_fmts.values())} total): {dict(u3d_fmts.most_common())}")
    print(f"[tex] Data/data/*.unity3d Shaders: {len(u3d_shaders)}")
    if u3d_errs:
        print(f"[tex] Data/data errors ({len(u3d_errs)}): {u3d_errs[:5]}")

    out = {
        "apk_fmts": dict(apk_fmts),
        "apk_shaders_count": len(apk_shaders),
        "apk_shaders": sorted(apk_shaders)[:200],
        "wmv_hdrs": wmv_hdrs,
        "wmv_fmts": dict(wmv_fmts),
        "wmv_errs": wmv_errs[:10],
        "u3d_fmts": dict(u3d_fmts),
        "u3d_errs": u3d_errs[:10],
    }
    (TMP_DIR / "tex_recon.json").write_text(json.dumps(out, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
