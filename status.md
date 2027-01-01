# Project Status — Honkai Impact 3rd v7.0 Offline (`Honkai-Impact-3rd-nx`)

- **Author:** Bánh Mì (`BanhMi93P`)
- **Version:** `1.0` (in development)
- **Renderer:** 100% Native `deko3d` (`dkgles3`) — ZERO Mesa / Vulkan
- **Target:** `sdmc:/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro`
- **Last Updated:** 2027-01-01

## Milestone Progress

| Milestone | Mô tả | Trạng thái | Ghi chú |
|---|---|---|---|
| **M0** | Project Scaffold, Tooling, Assets, Local Ryujinx & Docs | **Xong** | `resources/icon_256.jpg` (`256×256` baseline JPEG), `source/bh3_startup_blob.h` (`776 KB` zlib RGB565), `ryujinx/Ryujinx.exe`, `.tmp/tools/uam.exe` |
| **M1** | Deep Binary, Protection & Asset Recon (`tools/recon_bh3.py`) | **Xong** | `libunity.so` Unity `2017.4.18f1` (`51 svc#0`, `19 egl*`); `libil2cpp.so` `99.2%` unencrypted (`g_acf_array` stub); `server_entry.pyc` full `--static-map`; APK có cả ETC2 & ASTC |
| **M2** | NRO Skeleton, 4s Splash, Debug/Crash/Perf Logger & `deko3d` Smoke Test | **Xong** | `1.26 MB` NRO, NACP UTF-8 OK, Ryujinx portable trên `E:` verify 4.03s splash + `deko3d` 16.4ms/frame + `runtime.log`/`perf.csv` + `0` crash |
| **M3** | Staging Script, ELF64 Loader, Unity `2017.4.18f1` Bring-Up & Login | **Xong (100%)** | **Test #46 PASS:** `59.70 FPS (16.75 ms)`, `miss_sh=0`, `RAM=1,250/3,285 MB`, `VRAM=42/128 MB`, `0` crash. |
| **M4** | Embedded `server70` (Python 3.11) + Virtual Loopback | **Xong (100%)** | In-process loopback (`127.0.0.1:8081` & `16100`), sửa vòng lặp poll 1 Hz (`STAMINA_LOCK=168`, `FAR_FUTURE=2082758400`), short-circuit `/game_weather/`, ack `FinishPlotReq (1378)` & `UpdateAvatarTeamNotify (49)`. |
| **M5** | Complete `deko3d` Visuals, `shaders.dkpack`, Wwise `audren` & Stage `1-5` Combat | **Xong (Live HW)** | Đã vào **live 3D combat** trên Switch thật (0 crash, `miss_sh=0`, `shader_miss.log=0 B`, `29.5–30.0 FPS` giữa các đợt khựng). Đã bật lại **hardware ETC2 native Tegra X1** (`>=64px`), giữ crisp `<=1024px` (`mip_drop > 1024`), nạp toàn bộ `shaders.dkpack` (`30.31 MB`) vào RAM và giảm compaction yo-yo. |
| **M6** | Switch Controls, Perf/RAM & Log Tuning | **Đang tối ưu** | Đã hoàn tất đợt tối ưu lớn Test #7: `48×256 KB` (`12 MB`) SD block cache + `128 KB` stdio buffer, `shaders.dkpack` in-RAM, HW ETC2 native, `1581 MHz` safe / `1785 MHz` FastLoad + Dynamic Load Boost, cắt flush log đồng bộ (`gateway70.jsonl`/`dispatch70.jsonl`/`perf.csv`/`runtime.log`). |
| **M7** | Final Hardware Test & Packaging v1.0 | **Đã chuẩn bị GitHub repo + Web Installer (private-ready)** | **Build #25 (`PGO=use`):** `2,037,478 B` (`1.94 MB`), nạp đủ `27/27` `.gcda` (`MISSING_PROFILE=0`, `22/22` file hot-path khớp 100%, `0` ghi SD khi chơi), clock RAM đứng yên (0 ghi `EMC`), CPU `1581 MHz` / GPU `460.8 MHz` đặt 1 lần duy nhất, Cooperative Safepoint Boehm GC ổn định (`33/33` runs trong `5m37s`, `42–58 FPS`, `RAM=2,369/3,189 MB`). **GitHub Docs & Web Installer:** tạo `README.md`, `RELEASE_NOTES.md`, `LICENSE` (MIT, contributor `BanhMi93P`), `.gitignore`, `config.txt.example`, cập nhật `tools/stage_sd.py` (`bh3_global_local_signed_1.0(1).apk` + `bh3-2023-resources(1).zip` + 60 B CN AKPK stubs), xây dựng **Web Installer** tại `docs/` (`zip64.js`, `index.html`, `app.js`, `style.css`, `icon.jpg`) — **đã verify Node.js trên file thật `776.84 MB` APK (`2.5 ms`) và `29.19 GB` ZIP64 (`3.4 ms`, `1,859` entry `>4 GB`, magic `CRID` OK)**. Đã tạo `backup/backup7.zip` (`3.63 MB`). |

## Next Action
- **Đẩy lên GitHub (Private):** tạo repo private `honkai-impact-3rd-nx` trên tài khoản `BanhMi93P`, chạy `git remote add origin ...` + `git push -u origin main`, bật **GitHub Pages** (`main` / `/docs`) cho Web Installer (lưu ý GitHub Pages trên repo private yêu cầu gói Pro; nếu dùng free hãy đổi sang public sau khi sẵn sàng).
- **Test HW #25 (`PGO=use`):** copy ghi đè [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,037,478 B` / `1.94 MB`) vào `sdmc:/switch/Honkai-Impact-3rd-nx/`, xác nhận clock RAM đứng yên hoàn toàn, hết đơ máy và FPS mượt.
