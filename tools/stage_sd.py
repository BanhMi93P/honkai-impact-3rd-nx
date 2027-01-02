"""Stage Honkai Impact 3rd v7.0 APK + resources ZIP into switch/Honkai-Impact-3rd-nx/.
Creates:
  - lib/*.so (extracted arm64-v8a libraries)
  - base.apk (pure-STORED assets/ excluding chaquopy/ and server70/ for O(1) apkfs.c)
  - server70/ (loose Python 3.11 offline server files & catalogs)
  - python/ (extracted Chaquopy stdlib/bootstrap .imy + native .so modules)
  - resources/ (Data/, server-static/, StreamingAsb/android/, assets/Audio/, assets/Video/)
Modes:
  minimal -> fast iteration (~1.3 GB: core Data, server-static, .xmf, no 6GB USM or 11GB WMV)
  slim    -> playable SD (~20.4 GB: drops 6.24 GB CG .usm + unused voice pack)
  full    -> complete 29.19 GB extraction from resources ZIP
"""
import argparse
import os
import shutil
import zipfile
from pathlib import Path

ROOT = Path(r"e:\!port\Honkai Impact 3rd")
APK_PATH = ROOT / "bh3_global_local_signed_1.0(1).apk"
RES_ZIP = ROOT / "bh3-2023-resources(1).zip"
OUT = ROOT / "switch" / "Honkai-Impact-3rd-nx"

CN_AKPK_STUB = bytes.fromhex(
    "414b504b340000000100000014000000040000000400000004000000"
    "010000000c0000000000000073667800000000000000000000000000"
    "00000000"
)

KEEP_LIBS = [
    "libanort.so",
    "libunity.so",
    "libil2cpp.so",
    "libmain.so",
    "libulua.so",
    "libAkSoundEngine.so",
    "libAkGuitarDistortion.so",
    "libAkHarmonizer.so",
    "libAkPitchShifter.so",
    "libAkRecorder.so",
    "libAkStereoDelay.so",
    "libAkTimeStretch.so",
    "libcri_ware_unity.so",
    "libcri_mana_vpx.so",
    "libassetnativeplugin.so",
    "libMHYComboCrypto.so",
    "libastrolabe-crypto.so",
    "libenet.so",
    "libpython3.11.so",
    "libsqlite3_python.so",
    "libssl_python.so",
    "libcrypto_python.so",
    "libkqpatch.so",
    "libtersafe2.so",
]


def stage_apk(out_dir: Path, apk_path: Path = APK_PATH, skip_videos: bool = True):
    lib_dir = out_dir / "lib"
    srv_dir = out_dir / "server70"
    py_dir = out_dir / "python"
    data_dir = out_dir / "assets" / "bin" / "Data"
    lib_dir.mkdir(parents=True, exist_ok=True)
    srv_dir.mkdir(parents=True, exist_ok=True)
    py_dir.mkdir(parents=True, exist_ok=True)
    data_dir.mkdir(parents=True, exist_ok=True)

    base_apk_path = out_dir / "base.apk"
    print(f"[stage] Reading {apk_path.name}...")
    with zipfile.ZipFile(apk_path, "r") as zin, \
         zipfile.ZipFile(base_apk_path, "w", compression=zipfile.ZIP_STORED) as zout:
        stored_count = 0
        stored_bytes = 0
        for info in zin.infolist():
            name = info.filename
            if name.startswith("lib/arm64-v8a/"):
                bn = name.split("/")[-1]
                if bn in KEEP_LIBS:
                    dst = lib_dir / bn
                    if not dst.exists() or dst.stat().st_size != info.file_size:
                        with zin.open(info) as fi, open(dst, "wb") as fo:
                            shutil.copyfileobj(fi, fo, 1024 * 1024)
                        print(f"  [lib] {bn} ({info.file_size / 1048576:.2f} MB)")
                continue

            if name.startswith("assets/server70/"):
                rel = name[len("assets/server70/"):]
                if rel and not name.endswith("/"):
                    dst = srv_dir / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    with zin.open(info) as fi, open(dst, "wb") as fo:
                        shutil.copyfileobj(fi, fo, 262144)
                continue

            if name.startswith("assets/chaquopy/"):
                rel = name[len("assets/chaquopy/"):]
                if rel and not name.endswith("/"):
                    dst = py_dir / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    with zin.open(info) as fi, open(dst, "wb") as fo:
                        shutil.copyfileobj(fi, fo, 262144)
                    if name == "assets/chaquopy/stdlib-arm64-v8a.imy":
                        nat_dir = py_dir / "stdlib-native" / "arm64-v8a"
                        nat_dir.mkdir(parents=True, exist_ok=True)
                        unpacked = 0
                        with zipfile.ZipFile(dst, "r") as zimy:
                            for sub in zimy.infolist():
                                if sub.filename.endswith("/"):
                                    continue
                                sdst = nat_dir / sub.filename
                                if not sdst.exists() or sdst.stat().st_size != sub.file_size:
                                    sdst.parent.mkdir(parents=True, exist_ok=True)
                                    with zimy.open(sub) as sfi, open(sdst, "wb") as sfo:
                                        shutil.copyfileobj(sfi, sfo, 262144)
                                unpacked += 1
                        print(f"  [py] Unpacked {unpacked} native stdlib .so modules -> python/stdlib-native/arm64-v8a/")
                continue

            if name.startswith("assets/"):
                if skip_videos and name.startswith("assets/Video/"):
                    continue
                if name.endswith("/"):
                    continue
                # Extract critical Unity boot files loose as well for easy inspection
                if name in ("assets/bin/Data/boot.config", "assets/bin/Data/Managed/Metadata/global-metadata.dat"):
                    rel = name[len("assets/bin/Data/"):]
                    dst = data_dir / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    with zin.open(info) as fi, open(dst, "wb") as fo:
                        shutil.copyfileobj(fi, fo, 1024 * 1024)
                    print(f"  [loose] {rel} ({info.file_size / 1048576:.2f} MB)")
                # Pack everything under assets/ into pure-STORED base.apk
                raw = zin.read(info)
                zi = zipfile.ZipInfo(name)
                zi.compress_type = zipfile.ZIP_STORED
                zout.writestr(zi, raw)
                stored_count += 1
                stored_bytes += len(raw)

    print(f"[stage] base.apk built: {stored_count} entries, {stored_bytes / 1048576:.1f} MB (pure STORED)")


def want_resource(name: str, mode: str, voice: str, keep_cg: bool) -> bool:
    if mode == "full":
        return True
    if mode == "minimal":
        return (
            name.startswith("Data/") or
            name.startswith("server-static/") or
            name.endswith((".xmf", ".json", ".txt", ".m", ".status"))
        )
    if mode == "slim":
        if name.startswith("assets/Video/") and name.lower().endswith(".usm"):
            if "/PV_7.0_" in name:
                return True
            return keep_cg
        if name.startswith("assets/Audio/") and name.lower().endswith(".pck"):
            bn = name.split("/")[-1]
            is_jp = ("_JP_" in bn or "_JP." in bn)
            is_cn = ("_CN_" in bn or "_CN." in bn)
            if is_jp:
                return voice in ("jp", "all")
            if is_cn:
                return voice in ("cn", "all")
            return True
        return True
    return False


def stage_resources(out_dir: Path, mode: str, res_zip: Path = RES_ZIP, voice: str = "jp", keep_cg: bool = False, prune: bool = False):
    if mode == "none":
        print("[stage] Skipping resources ZIP (mode=none)")
        return
    res_dir = out_dir / "resources"
    res_dir.mkdir(parents=True, exist_ok=True)
    print(f"[stage] Syncing {res_zip.name} (mode={mode}, voice={voice}, keep_cg={keep_cg}, prune={prune}) -> {out_dir}...", flush=True)
    copied = 0
    total_b = 0
    stubbed = 0
    pruned = 0
    pruned_b = 0
    with zipfile.ZipFile(res_zip, "r") as zr:
        for info in zr.infolist():
            name = info.filename
            if name.endswith("/"):
                continue
            is_verify_txt = (name == "Data/Verify.txt")
            if (name.startswith("Data/data/") or name.startswith("StreamingAsb/") or
                name.startswith("assets/Video/") or name.startswith("assets/Audio/") or
                is_verify_txt):
                dst = out_dir / "files" / name
            else:
                dst = res_dir / name
            if not want_resource(name, mode, voice, keep_cg):
                # Write 60-byte valid Wwise AKPK stubs for skipped CN voice packs to suppress HD download popup
                bn = name.split("/")[-1]
                is_cn_pck = (name.startswith("assets/Audio/") and bn.lower().endswith(".pck") and ("_CN_" in bn or "_CN." in bn))
                if is_cn_pck and mode == "slim" and voice in ("jp", "none"):
                    if not dst.exists() or dst.stat().st_size != len(CN_AKPK_STUB):
                        dst.parent.mkdir(parents=True, exist_ok=True)
                        dst.write_bytes(CN_AKPK_STUB)
                        stubbed += 1
                    continue
                if prune and dst.exists():
                    sz = dst.stat().st_size
                    dst.unlink()
                    pruned += 1
                    pruned_b += sz
                continue
            if not is_verify_txt and dst.exists() and dst.stat().st_size == info.file_size:
                continue
            dst.parent.mkdir(parents=True, exist_ok=True)
            if is_verify_txt:
                raw_txt = zr.read(info).decode("utf-8", errors="replace")
                raw_txt = raw_txt.replace("\r\n", "\n").replace("\r", "\n")
                raw_txt = raw_txt.replace(
                    "/storage/emulated/0/Android/data/com.miHoYo.enterprise.NGHSoD/files/",
                    "/switch/Honkai-Impact-3rd-nx/files/",
                )
                new_bytes = raw_txt.encode("utf-8")
                if dst.exists() and dst.read_bytes() == new_bytes:
                    continue
                dst.write_bytes(new_bytes)
                copied += 1
                total_b += len(new_bytes)
                continue
            with zr.open(info) as fi, open(dst, "wb") as fo:
                shutil.copyfileobj(fi, fo, 1024 * 1024)
            copied += 1
            total_b += info.file_size
            if copied % 200 == 0:
                print(f"[stage] ... {copied} files ({total_b / 1073741824:.2f} GB)", flush=True)
    if stubbed:
        print(f"[stage] CN Wwise AKPK stubs written: {stubbed} files (60 B each)", flush=True)
    if prune:
        print(f"[stage] Pruned: {pruned} files ({pruned_b / 1073741824:.2f} GB freed)", flush=True)
    print(f"[stage] Resources extracted: {copied} new files, {total_b / 1048576:.1f} MB", flush=True)


def main():
    ap = argparse.ArgumentParser(description="Stage Honkai Impact 3rd v7.0 Offline for Nintendo Switch (deko3d)")
    ap.add_argument("--apk", type=Path, default=APK_PATH, help="Path to bh3_global_local_signed_1.0(1).apk")
    ap.add_argument("--resources", type=Path, default=RES_ZIP, help="Path to bh3-2023-resources(1).zip")
    ap.add_argument("--out", type=Path, default=OUT, help="Output Honkai-Impact-3rd-nx directory")
    ap.add_argument("--mode", choices=["none", "minimal", "slim", "full"], default="slim")
    ap.add_argument("--voice", choices=["jp", "cn", "none", "all"], default="jp")
    ap.add_argument("--keep-cg", action="store_true")
    ap.add_argument("--prune", action="store_true")
    ap.add_argument("--skip-apk", action="store_true")
    ap.add_argument("--keep-apk-videos", action="store_true")
    args = ap.parse_args()
    out_dir = args.out
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "save").mkdir(parents=True, exist_ok=True)
    (out_dir / "cache").mkdir(parents=True, exist_ok=True)
    (out_dir / "logs").mkdir(parents=True, exist_ok=True)
    if not args.skip_apk:
        stage_apk(out_dir, apk_path=args.apk, skip_videos=not args.keep_apk_videos)
    else:
        print("[stage] Skipping APK rebuild (--skip-apk)", flush=True)
    stage_resources(out_dir, args.mode, res_zip=args.resources, voice=args.voice, keep_cg=args.keep_cg, prune=args.prune)
    print("[stage] DONE.", flush=True)


if __name__ == "__main__":
    main()
