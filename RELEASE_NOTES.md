## What's New in `v1.0`

**Author / Contributor:** [Bánh Mì (BanhMi93P)](https://github.com/BanhMi93P)  
**Backend:** 100% Native `deko3d` (`dkgles3` + `8,178` `DKPK v4` precompiled shaders — ZERO Mesa / Gallium / Nouveau / Vulkan)  
**Web Installer:** [https://banhmi93p.github.io/honkai-impact-3rd-nx/](https://banhmi93p.github.io/honkai-impact-3rd-nx/)

> **⚠️ Copyright Notice:** This release contains **NO** copyrighted APK, game libraries (`libil2cpp.so`, `libunity.so`), `.wmv` bundles, `.usm` videos, `.pck` audio, or proprietary game data. Supply your own **`bh3_global_local_signed_1.0(1).apk`** and **`bh3-2023-resources(1).zip`** using the Web Installer or `tools/stage_sd.py` (see `README.md`).

### Highlights
- **100% Native `deko3d` Renderer** with **`8,178` precompiled Tegra X1 Maxwell `DKPK v4` shaders** (`miss_sh=0`, `shader_miss.log=0 B`) + hardware ETC2 decoding + `cpu_shadow`/`gpu_synced` desync fix.
- **Embedded Python 3.11 Offline `server70`** over virtual loopback (`127.0.0.1:8081` & `16100`) with local SQLite save persistence (`save/player.sqlite3`).
- **Cooperative Safepoint Boehm GC** (zero `svcSetThreadActivity` kernel pauses, per-thread `frozen` handshake, 15/15 `libil2cpp.so` instruction guards) keeping memory flat (~`2.1–2.4 GB` / `3,189 MB`).
- **Cortex-A57 GCC 16.1.0 `PGO=use` Build** (`-O3`, 27 real-Switch `.gcda` profiles, 22/22 hot-path modules matched 100%, **0 runtime SD writes**).
- **Rock-Steady Safe Clocks:** CPU **`1581 MHz`**, Handheld GPU **`460.8 MHz`**, **RAM (EMC) stock untouched** — zero `1331 ↔ 1600 MHz` switching, automatically backs off if external `sys-clk` is active.
- **Full Switch Controls & UI Polish:** Left Stick anchored `(155, 565) r=85` with radial deadzone, Right Stick 360° camera, hidden virtual joystick in combat, fixed dialogue font atlas clipping, fixed Victory `Leave` button rendering.
- **Native Wwise Audio (`audren`, `48 kHz` stereo)** + 60-byte Wwise AKPK stubs for skipped CN voice packs (no HD download prompt).

### Release Assets
- `Honkai-Impact-3rd-nx-v1.0.zip` — all-in-one Switch overlay package: `Honkai-Impact-3rd-nx.nro`, `shaders.dkpack` (`30.38 MB`), `files/hot_shaders.dkcache` (`1.28 MB`), `config.txt`, `startup.png`, the 7 Switch-patched `server70/*.py` scripts, and `README.md`.
- `Honkai-Impact-3rd-nx.nro` — standalone PGO-optimized Switch homebrew executable (`1.94 MB`).
- `shaders.dkpack` — standalone precompiled `DKPK v4` shader pack (`8,178` shaders, `30.38 MB`).
- `SHA256SUMS.txt` — SHA-256 checksums for all release assets.

### Quick Controls (Hướng dẫn nút nhanh)
- **Move / Camera:** `Left Stick` / `Right Stick` (360°).
- **Attack / Evade / Weapon / Ultimate:** `A` / `B` / `X` / `Y`.
- **Switch Valkyrie:** `L` (slot 1) / `R` (slot 2).
- **Perf HUD:** `L3` + `R3` or `+` + `-`.
- **Clean Exit:** `+` + `B`.
- **Menus / Dialogue / Pause / Leave / QTE:** 10-point Touchscreen.
