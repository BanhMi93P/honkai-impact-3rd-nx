<p align="center"><img width="240" height="240" alt="icon" src="icon.jpg" /></p>

<p align="center">
  <a href="https://ko-fi.com/banhmi93p"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support me on Ko-fi"></a>
</p>

# Honkai Impact 3rd v7.0 Offline — Nintendo Switch Port (`Honkai-Impact-3rd-nx`)

> Compatibility loader / wrapper for running **Honkai Impact 3rd v7.0 Global Offline** (`com.miHoYo.bh3global`, Android `arm64-v8a`, **Unity `2017.4.18f1`**, IL2CPP + embedded Python 3.11 offline `server70`) natively on **Nintendo Switch** (Atmosphère CFW) via **100% native `deko3d`** (`dkgles3` + offline `DKPK v4` shader pack).
>
> - **Author / Contributor:** [Bánh Mì (BanhMi93P)](https://github.com/BanhMi93P)
> - **Release Version:** `1.0`
> - **Web Installer (GitHub Pages):** [Open Browser SD Installer](https://banhmi93p.github.io/honkai-impact-3rd-nx/)
> - **Download:** [GitHub Releases (`Honkai-Impact-3rd-nx-v1.0.zip` / `Honkai-Impact-3rd-nx.nro` + `shaders.dkpack`)](https://github.com/BanhMi93P/honkai-impact-3rd-nx/releases)
> - **Current Status:** `v1.0` — Playable end-to-end on real Nintendo Switch hardware (Title, Hyperion Bridge, Dialogue, Story Stages 1–3+, Victory & Rewards):
>   - **100% Native `deko3d` Renderer (`dkgles3`, zero Mesa / Gallium / Nouveau / Vulkan)** with **`8,178`** precompiled Tegra X1 Maxwell `DKPK v4` shaders (`miss_sh=0`, `shader_miss.log=0 B`).
>   - **Embedded Python 3.11 Offline Server (`server70`)** running in-process over a virtual loopback (`127.0.0.1:8081` HTTP & `127.0.0.1:16100` TCP gateway) with local SQLite saves (`save/player.sqlite3`).
>   - **Cooperative Safepoint Boehm GC** (zero `svcSetThreadActivity` kernel pauses, per-thread `frozen` handshake, 15/15 `libil2cpp.so` instruction guards) keeping memory flat (~`2.1–2.4 GB` / `3,189 MB`).
>   - **Cortex-A57 GCC 16.1.0 PGO Build (`-O3`, 27 real-Switch `.gcda` profiles)** with **`32–58 FPS`** live gameplay performance.
>   - **Rock-Steady Safe Clocks:** CPU **`1581 MHz`**, Handheld GPU **`460.8 MHz`**, **RAM (EMC) stock untouched** (zero `1331 ↔ 1600 MHz` switching).
>   - **Native Wwise Audio via `audren`** (`48 kHz` stereo) & automatic **60-byte Wwise AKPK stubs** for skipped CN voice packs (suppresses the HD download prompt).
>   - **Joy-Con / Pro Controller + 10-Point Multi-Touch** with hidden virtual joystick & clean dialogue/UI rendering.

---

## ⚠️ Copyright & Legal Notice

This repository **ONLY contains the open-source loader/wrapper code, Switch runtime patches, documentation, and local Web Installer** — it contains **NO** copyrighted APKs, game binaries (`libil2cpp.so`, `libunity.so`, etc.), `.wmv` bundles, `.usm` videos, `.pck` audio, shader packs, or proprietary data from *Honkai Impact 3rd*.  
To play on your Nintendo Switch, you **must supply your own legally obtained Android files** for **Honkai Impact 3rd v7.0 Global Offline**.

---

## 1. Preparing Required Game Files

### Required Source Files (Exact Match Required)
Locate these **2 exact files** from your own Android *Honkai Impact 3rd v7.0 Global Offline* backup before running the installer:

| File Name | Approximate Size | Description |
|---|---:|---|
| **`bh3_global_local_signed_1.0(1).apk`** | `776.84 MB` | Android `arm64-v8a` APK (`com.miHoYo.bh3global` v7.0.0, Unity `2017.4.18f1` + `libil2cpp.so` + embedded `server70` + Chaquopy Python 3.11) |
| **`bh3-2023-resources(1).zip`** | `29.19 GB` | Full v7.0 resources ZIP64 archive (`StreamingAsb/android/*.wmv`, `assets/Audio/*.pck`, `assets/Video/*.usm`, `Data/data/*.unity3d`, `server-static/`) |

> **Important:**
> - **Do NOT rename or decompress `bh3-2023-resources(1).zip` manually.** Keep it as a single ZIP64 file — both the Web Installer and `tools/stage_sd.py` stream directly from it without doubling disk usage.
> - **Other APK versions or 32-bit `armeabi-v7a` builds** have different `libil2cpp.so` / `libunity.so` offsets and are **not supported**.
> - **SD Card Free Space:** **~20.5 GB** (Slim: JP voices + no CG `.usm`), **~26.8 GB** (JP voices + all CG `.usm`), or **~30.3 GB** (Full: JP + CN + all CG `.usm`). Every single file is `< 4 GB` (largest is `AUDIO_BGM_Default.pck`, `1,008.33 MB`), so **FAT32 is 100% supported**.

### Method A (Recommended) — GitHub Pages Web Installer
Open the **[Honkai Impact 3rd Switch Web Installer](https://banhmi93p.github.io/honkai-impact-3rd-nx/)** in **Chrome**, **Edge**, or **Brave** (Chromium desktop browser):

> *100% local in-browser processing — your files are NEVER uploaded anywhere.*

1. Select **`bh3_global_local_signed_1.0(1).apk`** — automatically verified for `lib/arm64-v8a/libil2cpp.so` & `libunity.so`.
2. Select **`bh3-2023-resources(1).zip`** — ZIP64 Central Directory parsed in `< 100 ms` (verified for `StreamingAsb/android/Blocks_7_0.xmf` & `Data/Verify.txt`).
3. *(Optional)* Select **`Honkai-Impact-3rd-nx-v1.0.zip`** (downloaded from [GitHub Releases](https://github.com/BanhMi93P/honkai-impact-3rd-nx/releases)) to install the `.nro`, `shaders.dkpack`, `config.txt`, and the 7 Switch-patched `server70/*.py` scripts in the same pass.
4. Choose your storage options:
   - **Voice Pack:** `JP Only + CN Stubs` *(Recommended, saves `3.62 GB`)* / `JP + CN All` / `CN Only` *(saves `3.87 GB`)* / `Core BGM/SFX Only` *(saves `7.49 GB`)*.
   - **CG Videos (`.usm`):** `Skip CG .usm` *(saves `6.24 GB`)* or `Keep All CG .usm`.
   - **Resume mode:** skip files that already exist with matching size (enabled by default).
5. Click **Choose Folder** and select **any folder on your PC drive** *(recommended for faster SSD/HDD speed — copy `switch/Honkai-Impact-3rd-nx/` to `sdmc:/switch/` afterward)*, **or** select your Switch SD card root (`sdmc:/`) / `switch/` directly.
6. Click **Start Install** — the installer automatically:
   - Extracts the 24 required `arm64-v8a` `.so` libraries → `lib/`
   - Extracts `server70/` & Python 3.11 runtime (`python/`)
   - Builds a **pure-`STORED` `base.apk`** for O(1) zero-overhead `apkfs.c` reads on Switch
   - Extracts selected resources directly into `files/` and `resources/` (streaming straight to SD with zero full-file RAM buffering)
   - Rewrites `Data/Verify.txt` paths from Android `/storage/emulated/0/...` → `/switch/Honkai-Impact-3rd-nx/files/`
   - Generates **60-byte Wwise AKPK stubs** for skipped CN voice packs so the game never prompts to download HD audio
   - Overlays the optional Release ZIP last and creates `save/`, `cache/`, `logs/`.

*(Using **Firefox** or **Safari**? Open the same Web Installer page, pick your Step 2 options, and click **Download 1-Click Windows Installer (`.bat` — No Python Needed)** — it uses built-in Windows PowerShell + `.NET ZipFile` ZIP64 with native Windows file/folder pickers and builds a pure-`STORED` `base.apk`. macOS/Linux users can click **Download Offline Python Installer (`.py`)** or use Method B below.)*

### Method B (Offline CLI) — `tools/stage_sd.py`
If you prefer maximum native PC disk speed or don't use a Chromium browser, place both files in the project folder and run:

```powershell
# Recommended Slim build (~20.4 GB: JP voices + 60-byte CN AKPK stubs, no 6.24 GB CG .usm)
python tools/stage_sd.py --mode slim --voice jp --prune

# Keep all CG videos (~26.7 GB)
python tools/stage_sd.py --mode slim --voice jp --keep-cg --prune

# Full extraction (~30.3 GB: JP + CN voices + all CG .usm)
python tools/stage_sd.py --mode full

# Custom source/destination paths
python tools/stage_sd.py --apk "D:\bh3_global_local_signed_1.0(1).apk" `
                         --resources "D:\bh3-2023-resources(1).zip" `
                         --out "E:\switch\Honkai-Impact-3rd-nx" `
                         --mode slim --voice jp
```

### Step C — Install the Switch Release Package
Download **`Honkai-Impact-3rd-nx-v1.0.zip`** from [GitHub Releases](https://github.com/BanhMi93P/honkai-impact-3rd-nx/releases) and extract directly to **`sdmc:/`** (**Overwrite / Replace** when prompted). This installs:
- `Honkai-Impact-3rd-nx.nro` *(PGO-optimized native `deko3d` build)*
- `shaders.dkpack` *(8,178 precompiled Tegra X1 Maxwell `DKPK v4` shaders, `30.38 MB`)*
- `files/hot_shaders.dkcache` *(startup hot-shader cache, `1.28 MB`)*
- `config.txt` *(release defaults)*
- `startup.png` *(optional 1280×720 startup splash)*
- The **7 Switch-patched `server70/*.py` scripts**: `block2_70.py`, `block7_70.py`, `block9_70.py`, `gateway70.py`, `handlers_b3.py`, `mission70.py`, `player_state.py`.

> **Important:** Always keep the Release versions of those 7 `server70/*.py` files — do **not** overwrite them with the unmodified APK copies (the Release scripts fix the 1 Hz stamina/shop poll loop, DLC talent NRE/OOM leak in Stage `1-5`, and `FinishPlotReq` handling).

---

## 2. Nintendo Switch SD Card Directory Structure

```text
sdmc:/
└── switch/
    └── Honkai-Impact-3rd-nx/
        ├── Honkai-Impact-3rd-nx.nro          <-- Switch homebrew executable (from Release)
        ├── shaders.dkpack                    <-- Precompiled deko3d shader pack (from Release)
        ├── config.txt                        <-- Release settings (auto-created if missing)
        ├── startup.png                       <-- Optional 1280×720 startup splash image (4s)
        ├── base.apk                          <-- Generated pure-STORED APK (by installer)
        ├── assets/bin/Data/
        │   ├── boot.config                   <-- Extracted from APK
        │   └── Managed/Metadata/
        │       └── global-metadata.dat       <-- Extracted from APK
        ├── lib/                              <-- 24 arm64-v8a .so libs (from APK)
        ├── python/                           <-- Chaquopy Python 3.11 runtime (from APK)
        ├── server70/                         <-- Offline server70 (keep 7 patched .py from Release!)
        ├── resources/server-static/          <-- From bh3-2023-resources(1).zip
        ├── files/
        │   ├── hot_shaders.dkcache           <-- From Release (optional speedup)
        │   ├── Data/
        │   │   ├── Verify.txt                <-- Patched paths (by installer)
        │   │   └── data/                     <-- 421 .unity3d bundles
        │   ├── StreamingAsb/android/         <-- 336 .wmv / .xmf asset bundles
        │   ├── assets/Audio/GeneratedSoundBanks/Android/ <-- BGM/SFX + JP + 60 B CN stubs
        │   └── assets/Video/                 <-- Version.txt (+ optional CG .usm)
        ├── save/                             <-- Auto-created (player.sqlite3 + playerprefs.tsv)
        ├── cache/                            <-- Auto-created
        └── logs/                             <-- Crash-only by default (crash.log on crash)
```

> **Important Runtime Notes:**
> - **Full RAM Required (Title Override):** Hold **`R`** while launching any installed title to open `hbmenu` in Full RAM mode, then launch **Honkai Impact 3rd**. **Applet Mode (Album) is NOT supported.**
> - **First-time Boot:** Initial startup decrypts `libil2cpp.so` (`~4.5s`), indexes `8,178` shaders (`~0.4s`), and initializes embedded Python 3.11 `server70` (`~2.5s`).

### `config.txt` Options
Edit `sdmc:/switch/Honkai-Impact-3rd-nx/config.txt` with any text editor:

| Key | Values | Default | Description |
|---|---|---|---|
| `res_handheld` | e.g. `960x540`, `1280x720` | `960x540` | Handheld render resolution hint |
| `res_docked` | e.g. `1280x720` | `1280x720` | Docked render resolution hint |
| `fps_cap` | `30` / `60` | `30` | Target frame rate cap hint |
| `safe_clocks` | `0` / `1` | `1` | Enable steady `clkrst` clock management |
| `oc_mode` | `0` / `1` / `2` | `1` | `0`=stock, `1`=safe (`1581 MHz` CPU / `460.8 MHz` HH GPU / **RAM stock untouched**), `2`=high |
| `splash_seconds` | `0..15` | `4` | `startup.png` splash duration in seconds |
| `splash_skip` | `0` / `1` | `0` | Allow pressing `A` / `+` to skip splash |
| `enable_audio` | `0` / `1` | `1` | Native Switch `audren` Wwise audio |
| `enable_video` | `0` / `1` | `0` | Video playback toggle |
| `debug` | `0` / `1` | `0` | Debug logging (`logs/crash.log` **always** writes on crash) |
| `force_debug_logs` | `0` / `1` | `0` | Keep `0` for smoothest play |
| `log_gl` / `log_jni` | `0` / `1` | `0` | Verbose GL/JNI tracing (requires `debug=1`) |
| `dump_shaders` | `0` / `1` | `0` | Dump unknown GLSL ES shaders |
| `perf_hud` | `0` / `1` | `0` | Show performance overlay at launch |
| `perf_csv` | `0` / `1` | `0` | Write 1 Hz `logs/perf.csv` telemetry |

### Troubleshooting: "Connection Failure" or Stuck on "Connecting to network..."
If you staged game files with an earlier installer, two missing files can halt startup right after boot:
- **"Connection Failure"** (`ModuleNotFoundError: No module named '_sqlite3'` in `logs/server70.log`): missing `python/stdlib-native/arm64-v8a/` (48 `.so` files unpacked from `python/stdlib-arm64-v8a.imy`).
- **Stuck on "Connecting to network..."** right after `GET /query_gateway -> 200`: missing `lib/libtersafe2.so` (`MonoGameEntry.OnAcceptAgreement()` calls `libtersafe2.so`).

All current installers (Web Installer, `.bat`, `.py`, and `tools/stage_sd.py`) include both fixes automatically. Simply hard-refresh (`Ctrl+F5`) the Web Installer and re-run with **Resume ON** pointing to your existing folder / SD card (no need to re-copy the 20 GB game files).

---

## 3. Controls (Hướng dẫn nút điều khiển)

### In-Combat Controls (Joy-Con / Pro Controller)

| Switch Control | Action / Chức năng |
|---|---|
| **Left Stick** | Move — 360° analog anchored at `(155, 565)` `r=85` with radial deadzone *(Di chuyển — nút ảo tự ẩn)* |
| **Right Stick** | 360° Camera / Look *(Xoay camera)* |
| **`A`** | Basic Attack *(Đánh thường)* |
| **`B`** | Evade / Dodge *(Né)* |
| **`X`** | Weapon Active Skill *(Kỹ năng vũ khí)* |
| **`Y`** | Ultimate *(Tuyệt kỹ)* |
| **`L`** | Switch Valkyrie 1 *(Đổi nhân vật 1)* |
| **`R`** | Switch Valkyrie 2 *(Đổi nhân vật 2)* |
| **Touchscreen** | Full 10-point multi-touch for all menus, dialogue, Pause, Leave, Next Stage, and QTE buttons |

### System Shortcuts

| Combo | Action / Chức năng |
|---|---|
| **`L3` + `R3`** or **`+` & `-`** | Toggle Performance HUD *(Bật/tắt bảng thông số FPS/RAM/Clock)* |
| **`+ (Plus)` + `B`** | Clean exit back to Homebrew Menu (`hbmenu`) |

---

## 4. Building from Source (Developers)

### Requirements
- **devkitPro / devkitA64** with `libnx`, `deko3d`, `switch-libpng`, `switch-zlib`, and `elf2nro`.
- **Python 3** (for `tools/prep_assets.py` / `tools/build_bh3_dksh_pack.py`).
- Windows PowerShell 5.1+.

### Build Commands (PowerShell)
```powershell
$env:TMP  = "$PWD\.tmp"
$env:TEMP = "$PWD\.tmp"

# Standard native deko3d build
.\tools\build_switch.ps1

# Profile-Guided Optimization build (reads 27 .gcda files from .tmp/pgo/K~/.tmp/build-deko3d/)
.\tools\build_switch.ps1 PGO=use
```
Output: `switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro` (`100%` native `deko3d`, `-ldeko3d -lpng -lz -lnx -lm -lstdc++`).

---

## 5. Troubleshooting, Logs & Contributors

- **Warning / immediate crash on stage load:** Hold **`R`** while launching any installed game to run `hbmenu` in **Full RAM mode** (Applet Mode is not supported).
- **Prompt asking to download HD audio:** Re-run the installer with `JP Only + CN Stubs` (or ensure the 30 60-byte Wwise AKPK stubs exist in `files/assets/Audio/GeneratedSoundBanks/Android/`).
- **Crash or texture issue:** Set `debug=1` in `config.txt` and attach `sdmc:/switch/Honkai-Impact-3rd-nx/logs/crash.log` (and `runtime.log`) when reporting issues.
- **External `sys-clk`:** The port respects external `sys-clk` profiles and never overrides your RAM/EMC clock.

### Contributors
- **[Bánh Mì (BanhMi93P)](https://github.com/BanhMi93P)** — Lead Porter, Native `deko3d` Backend, Cooperative Boehm GC, Offline `server70` Integration & Web Installer.
- Built upon the open-source SoLoader lineage (*TheFloW, fgsfds, Rinnegatamante*) and *libnx / deko3d* (devkitPro).
