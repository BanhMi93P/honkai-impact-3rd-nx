"""Restore all trimmed assets into switch/Honkai-Impact-3rd-nx/ and build the
standalone BM/ Switch SD overlay pack (exact SD root layout, real file copies).

Restores (read-only from original ZIP):
  - All assets/Video/*.usm (1,535 files, including PV_7.0_*.usm)
  - All assets/Audio/GeneratedSoundBanks/Android/*_CN_*.pck / *_CN.pck (30 files)

Also copies into BM/switch/Honkai-Impact-3rd-nx/:
  - Honkai-Impact-3rd-nx.nro, base.apk (full w/ APK videos), shaders.dkpack,
    startup.png, config.txt
  - lib/, python/, server70/ (no __pycache__/*.pyc), assets/
  - files/Data/Verify.txt, files/assets/Video/Version.txt,
    files/hot_shaders.dkcache, files/.dkpack_stamp
  - 5 patched resources/server-static/ files
  - Empty save/, logs/, logs/shaders/, logs/dumped_shaders/, cache/ dirs
"""
from __future__ import annotations

import shutil
import zipfile
from pathlib import Path

ROOT = Path(r"e:\!port\Honkai Impact 3rd")
RES_ZIP = ROOT / "Honkai Impact-2023-resources(1).zip"
SD = ROOT / "switch" / "Honkai-Impact-3rd-nx"
BM = ROOT / "BM" / "switch" / "Honkai-Impact-3rd-nx"

BUF_SIZE = 4 * 1024 * 1024

TOP_FILES = [
    "Honkai-Impact-3rd-nx.nro",
    "base.apk",
    "shaders.dkpack",
    "startup.png",
    "config.txt",
]

FULL_DIRS = [
    "lib",
    "python",
    "server70",
    "assets",
]

SPECIFIC_FILES = [
    "files/Data/Verify.txt",
    "files/assets/Video/Version.txt",
    "files/hot_shaders.dkcache",
    "files/.dkpack_stamp",
    "resources/server-static/asset_bundle/android01/1.0/event/android_compressed/ResourceVersion.unity3d",
    "resources/server-static/asset_bundle/android01/1.0/event/build.status",
    "resources/server-static/asset_bundle/android01/1.0/ai/editor_compressed/ResourceVersion.unity3d",
    "resources/server-static/asset_bundle/android01/1.0/ai/build.status",
    "resources/server-static/asset_bundle/overseas01/1.1/data/editor_compressed/patch/patchconfig.xmf",
]

EMPTY_DIRS = [
    "save",
    "logs",
    "logs/shaders",
    "logs/dumped_shaders",
    "cache",
]


def is_trimmed_resource(name: str) -> str | None:
    if name.startswith("assets/Video/") and name.lower().endswith(".usm"):
        return "usm"
    return None


def copy_file_streamed(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    with open(src, "rb") as fi, open(dst, "wb") as fo:
        shutil.copyfileobj(fi, fo, BUF_SIZE)


def main() -> None:
    if not RES_ZIP.is_file():
        raise FileNotFoundError(RES_ZIP)
    if not SD.is_dir():
        raise FileNotFoundError(SD)

    BM.mkdir(parents=True, exist_ok=True)
    for d in EMPTY_DIRS:
        (BM / d).mkdir(parents=True, exist_ok=True)

    restored_sd_cnt = 0
    restored_sd_bytes = 0
    bm_usm_cnt = 0
    bm_usm_bytes = 0
    bm_cn_cnt = 0
    bm_cn_bytes = 0
    processed = 0

    print(f"[bm] Scanning & restoring trimmed resources from {RES_ZIP.name}...", flush=True)
    with zipfile.ZipFile(RES_ZIP, "r") as zr:
        targets = []
        for info in zr.infolist():
            if info.is_dir():
                continue
            kind = is_trimmed_resource(info.filename)
            if kind is not None:
                targets.append((kind, info))
        print(f"[bm] Matched {len(targets)} entries in ZIP.", flush=True)

        for kind, info in targets:
            rel = Path("files") / info.filename
            sd_dst = SD / rel
            bm_dst = BM / rel

            need_sd = (not sd_dst.is_file() or sd_dst.stat().st_size != info.file_size)
            need_bm = (not bm_dst.is_file() or bm_dst.stat().st_size != info.file_size)

            if need_sd:
                sd_dst.parent.mkdir(parents=True, exist_ok=True)
                with zr.open(info, "r") as fi, open(sd_dst, "wb") as fo:
                    shutil.copyfileobj(fi, fo, BUF_SIZE)
                restored_sd_cnt += 1
                restored_sd_bytes += info.file_size

            if need_bm:
                copy_file_streamed(sd_dst, bm_dst)

            if kind == "usm":
                bm_usm_cnt += 1
                bm_usm_bytes += info.file_size
            else:
                bm_cn_cnt += 1
                bm_cn_bytes += info.file_size

            processed += 1
            if processed % 200 == 0:
                print(
                    f"[bm] ... {processed}/{len(targets)} files "
                    f"(SD new={restored_sd_cnt}, BM usm={bm_usm_cnt}, cn={bm_cn_cnt})",
                    flush=True,
                )

    print("[bm] Copying top-level port files...", flush=True)
    port_cnt = 0
    port_bytes = 0
    apk_bytes = 0
    for fn in TOP_FILES:
        src = SD / fn
        if not src.is_file():
            raise FileNotFoundError(f"Missing required port file: {src}")
        dst = BM / fn
        if not dst.is_file() or dst.stat().st_size != src.stat().st_size or src.stat().st_mtime > dst.stat().st_mtime:
            copy_file_streamed(src, dst)
        sz = src.stat().st_size
        if fn == "base.apk":
            apk_bytes = sz
        else:
            port_cnt += 1
            port_bytes += sz

    print("[bm] Copying full port directories (lib, python, server70, assets)...", flush=True)
    for dname in FULL_DIRS:
        sdir = SD / dname
        if not sdir.is_dir():
            raise FileNotFoundError(f"Missing required port dir: {sdir}")
        for p in sdir.rglob("*"):
            if not p.is_file():
                continue
            rel_p = p.relative_to(SD)
            if "__pycache__" in rel_p.parts or p.suffix.lower() == ".pyc":
                continue
            dst = BM / rel_p
            if not dst.is_file() or dst.stat().st_size != p.stat().st_size or p.stat().st_mtime > dst.stat().st_mtime:
                copy_file_streamed(p, dst)
            port_cnt += 1
            port_bytes += p.stat().st_size

    print("[bm] Copying staged/patched files...", flush=True)
    for rel_s in SPECIFIC_FILES:
        src = SD / rel_s
        if not src.is_file():
            raise FileNotFoundError(f"Missing required staged/patched file: {src}")
        dst = BM / rel_s
        if not dst.is_file() or dst.stat().st_size != src.stat().st_size or p_newer(src, dst):
            copy_file_streamed(src, dst)
        port_cnt += 1
        port_bytes += src.stat().st_size

    gb = 1024 ** 3
    mb = 1024 ** 2
    total_cnt = 0
    total_bytes = 0
    max_file = ("", 0)
    for p in BM.rglob("*"):
        if p.is_file():
            sz = p.stat().st_size
            total_cnt += 1
            total_bytes += sz
            if sz > max_file[1]:
                max_file = (str(p.relative_to(BM)), sz)

    free_bytes = shutil.disk_usage(ROOT).free
    print("\n=== BM PACK SUMMARY ===")
    print(f"Restored into SD (new/updated): {restored_sd_cnt} files, {restored_sd_bytes / gb:.2f} GB")
    print(f"BM Videos (.usm):               {bm_usm_cnt} files, {bm_usm_bytes / gb:.2f} GB")
    print(f"BM CN Voices (.pck):            {bm_cn_cnt} files, {bm_cn_bytes / gb:.2f} GB")
    print(f"BM base.apk (w/ APK videos):    1 file, {apk_bytes / mb:.2f} MB")
    print(f"BM Port & patched files:        {port_cnt} files, {port_bytes / mb:.2f} MB")
    print(f"BM TOTAL:                       {total_cnt} files, {total_bytes / gb:.2f} GB")
    print(f"BM Max single file:             {max_file[0]} ({max_file[1] / mb:.2f} MB) -> FAT32 {'OK' if max_file[1] < 4 * gb else 'TOO BIG!'}")
    print(f"E: Free space remaining:        {free_bytes / gb:.2f} GB")


def p_newer(src: Path, dst: Path) -> bool:
    return src.stat().st_mtime > dst.stat().st_mtime


if __name__ == "__main__":
    main()
