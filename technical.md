# Technical Specification — Honkai Impact 3rd v7.0 Offline (`Honkai-Impact-3rd-nx`)

> Tài liệu kỹ thuật chính thức của dự án port **Honkai Impact 3rd v7.0 Offline** (Android `arm64-v8a`, Unity `2017.4.18f1`, IL2CPP, embedded `server70` Python 3.11) lên **Nintendo Switch** (Atmosphère CFW) bằng **100% Native `deko3d` (`dkgles3`)** — ZERO Mesa / Gallium / Nouveau / Vulkan.

---

## 1. Metadata & Quy ước dự án

| Hạng mục | Giá trị |
|---|---|
| **Tên game** | *Honkai Impact 3rd* (v7.0 Global Offline Local) |
| **Target / NRO** | `Honkai-Impact-3rd-nx.nro` (`sdmc:/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro`) |
| **Tác giả (NACP UTF-8)** | `Bánh Mì` (`0x42,0xC3,0xA1,0x6E,0x68,0x20,0x4D,0xC3,0xAC`) |
| **Phiên bản (NACP)** | `1.0` |
| **Icon / Startup** | `icon.jpg` (`512×512` → `resources/icon_256.jpg` `256×256` baseline JPEG) / `startup.png` (`1280×720` PNG, hiển thị **4.0s**) |
| **Renderer** | **100% Native `deko3d` (`dkgles3`)** (`-ldeko3d`, không Mesa/Vulkan) |
| **Workspace** | `e:\!port\Honkai Impact 3rd` |
| **Temp duy nhất** | `e:\!port\Honkai Impact 3rd\.tmp\` (không lưu trên `C:`) |
| **Shell** | **PowerShell only** (không dùng `cmd`) |
| **Ryujinx nội bộ** | `e:\!port\Honkai Impact 3rd\ryujinx\Ryujinx.exe` (copy từ `E:\!port\sekiro\ryujinx\bin\`) |
| **Patched UAM** | `e:\!port\Honkai Impact 3rd\.tmp\tools\uam.exe` (`UAM_BANJO_FLAGS=0`) |
| **Toolchain** | `C:\devkitPro` (`devkitA64`, `libnx`, `deko3d 0.5.0-1`, `libpng`, `zlib`) |

> **Quy tắc ổ đĩa:** Ổ `C:` chỉ còn `~13.8 GB` trống, ổ `E:` còn `~68.6 GB` trống. Mọi cache, build, temp, staging và Ryujinx SD junction phải nằm trên ổ `E:` (junction 0 byte tại `%APPDATA%\Ryujinx\sdcard\switch\Honkai-Impact-3rd-nx`).

---

## 2. Kết quả Recon sơ bộ (M0)

### 2.1. Nguồn dữ liệu gốc (CHỈ ĐỌC — KHÔNG SỬA)
- **APK:** `Honkai Impact_global_local_signed_1.0(1).apk` (`814,579,680` B / `776.8 MB`, `2,445` entries, `arm64-v8a`)
- **Resources ZIP:** `Honkai Impact-2023-resources(1).zip` (`31,338,615,989` B / `29.19 GB` giải nén, `2,388` entries, **0 file ≥ 4 GB**)
  - `assets/Audio`: `79` file, `11,471.7 MB` (`.pck`)
  - `StreamingAsb/android`: `336` file, `11,374.4 MB` (`.wmv`, header `UnityFS\x00\xceN\xee\x1e\x9e7q<`)
  - `assets/Video`: `1,536` file, `6,390.8 MB` (`.usm`)
  - `Data/data`: `421` file, `549.2 MB` (`.unity3d`)
  - `server-static`: `14` file, `~100 MB`
- **APK `assets/bin/Data/boot.config`:** `wait-for-native-debugger=0`
- **APK `assets/bin/Data/Managed/Metadata/global-metadata.dat`:** `63,745,080` B, magic `0x0059484d` (`MHY\0`, encrypted)

### 2.2. Thư viện Native `lib/arm64-v8a/` (36 file `.so`)
| Library | Kích thước file | `VA span` | `PT_LOAD memsz` | `svc #0` | Ghi chú |
|---|---:|---:|---:|---:|---|
| `libunity.so` | `29.55 MB` | `31.44 MB` | `31.42 MB` | `51` | Unity **`2017.4.18f1`**, `GLESv2`/`GLESv3`/`EGL` |
| `libil2cpp.so` | `256.06 MB` | `260.49 MB` | `260.46 MB` | `8` | 7 `PT_LOAD`, `DT_NEEDED: libanort.so` |
| `libmain.so` | `2.07 MB` | `2.16 MB` | `0.65 MB` | `1` | 4 `PT_LOAD`, cần audit M1 |
| `libulua.so` | `8.01 MB` | `8.18 MB` | `6.68 MB` | `3` | 4 `PT_LOAD`, `DT_NEEDED: libanort.so` |
| `libanort.so` | `1.12 MB` | — | `1.13 MB` | `11` | Anti-cheat/runtime support |
| `libtersafe2.so` | `6.78 MB` | — | `5.56 MB` | `2` | Tencent anti-cheat |
| `libAkSoundEngine.so` | `2.02 MB` | `2.11 MB` | `2.10 MB` | `0` | Wwise + 6 DSP plugins (`OpenSLES`) |
| `libcri_ware_unity.so` | `2.03 MB` | `2.57 MB` | `2.51 MB` | `0` | CRIWARE (`GLESv2`/`EGL`/`OpenSLES`) |
| `libcri_mana_vpx.so` | `0.43 MB` | — | — | — | VPX video decoder |
| `libassetnativeplugin.so` | `0.95 MB` | `1.01 MB` | `0.95 MB` | — | Asset streaming plugin |
| `libpython3.11.so` | `5.14 MB` | `5.43 MB` | `5.40 MB` | `0` | Chaquopy Python 3.11 runtime |
| `libsqlite3_python.so` | `1.16 MB` | — | — | — | SQLite cho `server70` |
| `libkqpatch.so` | `0.01 MB` | `0.02 MB` | `0.01 MB` | — | Mod memory patch helper (`KqPatch`) |

### 2.3. Offline Server (`assets/server70/`)
- **32 file `.py`** (`1,311.3 KB`), **50 file JSON/data** (`7,335.2 KB`).
- **100% Python 3.11 stdlib thuần** (không có dependency ngoài).
- **Endpoints:** HTTP Dispatch/SDK/Static `127.0.0.1:8081`, TCP Game Gateway `127.0.0.1:16100`.
- `assets/server_env_config.json` đã trỏ sẵn các URL SDK/dispatch về `http://127.0.0.1:8081`.
- Lưu trữ save: SQLite (`player.sqlite3`).

### 2.4. Tham khảo nội bộ trên `E:\!port\`
- **`Hyper_Front_Offline/source/`:** Latest 100% native `deko3d` (`dkgles3/`), Wwise `audren` (`hf_opensles.c`), CPython 3 Bionic shims (`libc_shim.c`), `hf_log.c`, `hf_crash_handler.c`, `hf_perf.c`, `hf_hud.c`, `hf_startup.c`, `hf_config.c`, `so_util.c`, `nx_clocks.c`, `build_hf_dksh_pack.py`.
- **`Fate Seeker/Fate-Seeker_build/source/`:** Unity Android IL2CPP JNI/lifecycle/AssetManager/O(1) pure-STORED `base.apk` (`android_native_unity.c`, `unity_glue.c`, `unity_jni.c`, `unity_imports.c`, `apkfs.c`, `fakefd.c`).

---

## 3. Phân tích chuyên sâu (M1 — ĐÃ XÁC MINH)

### 3.1. `PT_LOAD`, `DT_INIT_ARRAY`, Packer & Anti-Cheat Audit
| Library | `e_entry` | `PT_LOAD` | `DT_INIT` | `DT_INIT_ARRAY` | `EXP` | `UND` | `svc #0` | Đánh giá |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| `libunity.so` | `0x0` | `4` | `0x0` | `392` (`0x1cc8cb0`) | `50` | `382` | **`51`** | **Unencrypted Unity `2017.4.18f1`**; xuất `JNI_OnLoad@0x118c534`; `19/51` `svc #0` xác minh là `kill(getpid(), SIGKILL)` (`x10=0x81`), `32` vị trí còn lại dùng thanh ghi động |
| `libil2cpp.so` | `0x0` | `7` | `0x103f9000` | `11` (`0x103f6f00`) | `538` | `240` | **`8`** | **99.2% unencrypted ARM64** (`.text`: `33,712` `ret`, `il2cpp`: `245,127` `ret`, `2,188/2,206` trang 64KB bình thường); export tên bị Caesar shift +5 (`__start_il2cpp@0x5f5bfcc`); `8/8` `svc #0` đều là `exit_group`; chỉ import `g_acf_array` từ `libanort.so`; `LOAD[5]` có chuỗi `libmono.so`/`libil2cpp.so` |
| `libmain.so` | `0x3cd0` | `4` | `0x18238` | `1` (`0x2ebe8`) | `1` | `48` | `1` | Stub ACE/MTP (`0x18238`, giống `libulua`/`libtersafe2`), `LOAD[3]@0x221000` chứa code `NativeLoader` gốc (`6 KB`, `7` `ret`). **Bỏ qua `libmain.so` và gọi thẳng `libunity.so` `JNI_OnLoad`** |
| `libulua.so` | `0x3cd0` | `4` | `0x7b238` | `1` (`0x91be8`) | `6,219` | `239` | `3` | Stub ACE/MTP (`0x7b238`), `LOAD[3]@0x284000` (`5.8 MB`, `5,262` `ret`), `Lua 5.x`, chỉ import `g_acf_array` từ `libanort.so` |
| `libtersafe2.so` | `0x3cd0` | `4` | `0x1b238` | `1` (`0x31be8`) | `66` | `300` | `2` | Tencent anti-cheat — **STUB an toàn** |
| `libanort.so` | `0x7be0` | `2` | — | `5` | `4` | `120` | `11` | Chỉ cần export `g_acf_array` stub cho `libil2cpp`/`libulua` (`10/11` `svc #0` là `exit_group`) |
| `libAkSoundEngine.so` | `0x0` | `2` | — | `184` | `1,450` | `136` | `0` | Wwise sạch, `OpenSLES` + `AAsset` |
| `libcri_ware_unity.so` | `0x29370` | `2` | — | `0` | `628` | `177` | `0` | CRIWARE sạch, `11 EGL + 16 GLES2 + OpenSLES` |
| `libcri_mana_vpx.so` | `0xbfe0` | `2` | — | `1` | `515` | `38` | `0` | VPX decoder sạch |
| `libassetnativeplugin.so` | `0x41700` | `2` | — | `2` | `2,250` | `134` | `1` | Plugin streaming sạch |
| `libpython3.11.so` | `0x0` | `3` | — | `0` | `1,657` | `317` | `0` | CPython 3.11 sạch |
| `libsqlite3_python.so` | `0x0` | `3` | — | `0` | `279` | `86` | `0` | SQLite sạch |
| `libssl_python.so` | `0x0` | `3` | — | `2` | `603` | `591` | `0` | OpenSSL (lấy `343` sym từ `libcrypto_python.so`) |
| `libcrypto_python.so` | `0x0` | `3` | — | `2` | `5,873` | `145` | `0` | OpenSSL crypto sạch |

> **Cảnh báo `svc #0` quan trọng:** Trong `libunity.so` (`0x97c610`, v.v.), tối thiểu `19/51` lệnh `svc #0` là bẫy `kill(getpid(), SIGKILL)` (`x10=0x81`, `w8=9`). Mọi `svc #0` trong `libunity.so`, `libil2cpp.so`, `libulua.so` phải được patch trampoline/NOP trong `so_util.c` khi nạp.

### 3.2. `assets/chaquopy/app.imy` → `server_entry.pyc` (Boot Contract của `server70`)
`server70.run_server70.main()` được gọi trong thread daemon `server70-main` với các tham số chính:
- `--host 127.0.0.1 --bind 127.0.0.1 --http-port 8081 --game-port 16100`
- `--static-root <root>/server-static --static-overlay <root>`
- `--asset-bundle-base /asset_bundle/usa01/1.1`
- `--state-file <root>/save/player.sqlite3 --log-dir <root>/logs`
- `--static-map` (18 cặp URL→thư mục):
  - `/asset_bundle/{usa01,overseas01}/1.1/data/editor_compressed/data/` → `Data`
  - `/asset_bundle/{usa01,overseas01}/1.1/data/` → `server-static/asset_bundle/overseas01/1.1/data`
  - `/asset_bundle/{usa01,overseas01}/1.1/event/` → `server-static/asset_bundle/android01/1.0/event`
  - `/asset_bundle/{usa01,overseas01}/1.1/ai/` → `server-static/asset_bundle/android01/1.0/ai`
  - `/com.miHoYo.bh3oversea/Video/` → `assets/Video`
  - `/tmp/com.miHoYo.bh3global/StreamingAsb/7_0_0/android/HD/asb/` & `/com.miHoYo.bh3oversea/.../asb/` → `StreamingAsb/android`
  - `/tmp/Original/StreamingAsb/7_0_0/android/HD/patch/` & `/com.miHoYo.bh3oversea/.../patch/` → `server-static/tmp/Original/StreamingAsb/7_0_0/android/HD/patch`
  - `/tmp/com.miHoYo.bh3global/Audio/Android/7_0/0/` & `/com.miHoYo.bh3oversea/Audio/Android/7_0/0/` → `assets/Audio/GeneratedSoundBanks/Android`

### 3.3. Texture2D Format & Shader Recon
- **APK `PlayerSettings`:** `productName: Honkai Impact 3rd`, `bundleVersion: 7.0.0`, `colorSpace: 0` (Gamma).
- **APK `assets/bin/Data` (80 file lớn nhất — `89` Texture2D, `41` built-in shaders):**
  - `RGBA32`: `36`, `RGBA4444`: `33`, `ETC2_RGBA8`: `9`, `ETC_RGB4`: `6`, `ASTC_RGBA_6x6`: `2`, `RGB24`: `2`, `Alpha8`: `1`.
  - **Nhận xét quan trọng:** Có mặt cả **ETC2/ETC1** lẫn **ASTC**! Do `deko3d` không có `DkImageFormat` phần cứng cho ETC2/EAC, cần bổ sung **software ETC1/ETC2→RGBA8 decoder** trong `source/dkgles3/dk_resources.c` (và mip-cap/giới hạn bộ nhớ).
- **`StreamingAsb/android/*.wmv` (`333` file):** Header bắt đầu bằng `UnityFS\0` nhưng metadata `8..35` bị **obfuscate/XOR tùy chỉnh** (`ce 4e ee 1e 9e 37 71 3c ...`), `libunity.so` gốc sẽ tự đọc & giải mã nguyên bản ở runtime. Tỷ lệ texture trong `.wmv` sẽ được đo chính xác qua hook `glCompressedTexImage2D` trong `dkgles3` ở M3!

### 3.4. Ma trận Symbol `UND` (`536` game core / `939` Python)
- **Game core (`536` unique):** `libc/math/other: 366`, `pthread/sem: 53`, `Android/NDK: 36`, `GL/EGL: 35`, `Socket/Net: 29`, `OpenSLES: 9`, `dlfcn: 6`, `C++ABI: 2`.
  - **`libunity.so`:** `19` hàm `egl*` (không link trực tiếp `gl*`, resolve động qua `eglGetProcAddress`!), `26` hàm Android (`ANativeWindow_*`, `ASensor*`, `ALooper_*`, `__android_log_*`).
  - **`libcri_ware_unity.so`:** `11` `egl*` + `16` `gl*` + `8` OpenSLES + `8` AAsset.
  - **`libAkSoundEngine.so`:** `5` OpenSLES + `8` AAsset.
  - **`libil2cpp.so`:** `0` GL/EGL, `0` OpenSLES, chỉ `__android_log_print`, `dl*`, `socket/connect`, `libc/pthread`.
- **Chi tiết đầy đủ:** `.tmp/recon_report.json`, `.tmp/undef_matrix.json`, `.tmp/tex_recon.json`.

---

## 4. Kiến trúc hệ thống & Log Debug
- `sdmc:/switch/Honkai-Impact-3rd-nx/config.txt`
- `sdmc:/switch/Honkai-Impact-3rd-nx/logs/`:
  - `runtime.log`
  - `crash.log` (ARM64 registers, `module+0xoffset` backtrace, stack hex dump, ring-buffer tail)
  - `perf.csv` (1 Hz telemetry)
  - `gl_trace.log`, `jni_trace.log`, `server70.log`, `shader_miss.log`, `dumped_shaders/`

---

## 5. Nhật ký thay đổi & Kết quả Test Ryujinx

### M3 Tests #11–#21 — **ĐỘT PHÁ: `libil2cpp.so` + `MoleMole` + `182/182` Native `deko3d` Shaders + `Blocks_7_0.xmf`** (2026-12-30)
- **Test #11–#13 (Fix `GetJavaVM` + `apkfs` + Ryujinx `portable/bis`):**
  - Implement JNI `GetJavaVM` (slot 219), `NewObject`/`V`/`A` (`String([B)`, `String(String)`, `Scanner(InputStream)`), `AssetManager.open` + `Scanner` đọc từ `apkfs`, wire `apkfs` + fallback `resources/` vào `libc_shim.c` (`hf_open`/`hf_openat`/`hf_fopen`/`hf_stat`/`hf_fstat`/`hf_read`/`hf_pread`/`hf_lseek`/`hf_close`) và `android_ndk_shim.c` (`apk_off`), chuyển đường dẫn managed sang Unix-rooted (`/switch/Honkai-Impact-3rd-nx/...`).
  - Sao chép `bis/system` (`325.2 MB`) vào `ryujinx/portable/bis/system` trên `E:` (tự chủ hoàn toàn, 0 byte ghi lên `C:`).
  - Sửa triệt để crash `libunity.so+0x58f20c`. Phát hiện lỗi kế tiếp khi bật `SoftwarePageTable`: `VA=0x68637461702F7365` (`"es/patch"`) do `String.length()` trả `0` làm tràn `alloca(32)` ở `libunity.so+0x1180500` (`patch.1.com.miHoYo.bh3global.obb`).
- **Test #14 (Fix `String.length()` + Ryujinx `HostMapped`):**
  - Bổ sung `length`/`hashCode`/`indexOf`/`isEmpty` trong `bh3_unity_boot.c`, chuyển Ryujinx sang `HostMapped`.
  - Unity in đầy đủ `SystemInfo DeviceModel = Nintendo Nintendo Switch, CPU = ARM64 FP ASIMD AES, Cores = 3, Memory = 2304mb`, `ApplicationInfo com.miHoYo.bh3global version 7.0.0`, `Version '2017.4.18f1 (0)', Scripting Backend 'il2cpp'`. Sau đó dừng ở `AlertDialog` vì `UnityPlayer.loadLibrary()` trả `false`.
- **Test #15 (Fix `loadLibrary() -> true`):**
  - Vào thẳng `libil2cpp.so`! Tự giải nén toàn bộ `etc/mono/*` từ `base.apk`, mở `global-metadata.dat` (`63,745,080 B`). Boehm GC gọi `abort()` do thiếu `/proc/self/stat`.
- **Test #16 (Thêm `/proc/self/stat` với `startstack` thực từ `svcQueryMemory`):**
  - Vượt qua `/proc/self/stat`, Boehm GC gọi `abort()` ở `sigfillset failed`.
- **Test #17 (Bổ sung POSIX `sig*` Bionic ARM64 64-bit bitmask trong `hf_imports.c`):**
  - Chạy trọn **35s, `0` crash** (`runtime.log = 143.8 KB`), `libil2cpp.so` + `MoleMole.*` khởi động (`SceneMainLight`, `dlopen(libOpenSLES.so)`, `nativeRender() #0 -> cont=1`, `nativeRender() #1`).
  - `apkfs` phục vụ trong suốt `sharedassets0.assets.split5..8` từ `base.apk`.
  - **`dkgles3` dump `182` shader GLSL ES 3.0 thực của Honkai Impact 3rd** ra `logs/shaders/`.
  - `tools/build_bh3_dksh_pack.py` + `uam.exe` (`UAM_BANJO_FLAGS=0`) biên dịch thành công **`182 / 182` (100.00%, `FAIL=0`)** trong 13s → `switch/Honkai-Impact-3rd-nx/shaders.dkpack` (`0.33 MB`, `184` entries DKPKv4).
- **Test #18–#19 (`shaders.dkpack` + `ReflectionHelper` + `Class.forName` + `Uri.encode/decode` + `dkgles_get_diag_summary`):**
  - `dkgles3` index `184` shader DKPKv4 trong **`13 ms`**, **`MISS shader = 0`**, **`GLSL link failed = 0`**, **`UNIMPL = 0`**, cubemap & 3D texture upload OK (`gpfifo=149`, `stg=2888KB`, `img=21/128MB`, `0` crash).
  - Xác định nguyên nhân `NullReferenceException` trong `MoleMole.ApplicationManager..ctor()`: `UnityPlayer.currentActivity` → `OverrideNativeActivity.getWindow()` → `WindowManager.getAttributes()` trả `NULL`.
- **Test #20–#21 (Fix `currentActivity`, `getWindow`, `getAttributes`, `NetworkInfo`):**
  - **`0` `NullReferenceException`!** `ApplicationManager..ctor()` PASS, `libassetnativeplugin.so` nạp (`RegisterReportLogCallBack -> [so]`), mở thành công **`resources/StreamingAsb/android/Blocks_7_0.xmf` (`9.13 MB`)** qua fallback `[io/RES-FB]`!
  - Ghi nhận duy nhất 1 slot chưa implement: `[jni/UNIMPL] slot=109` (`SetIntField` cho `layoutInDisplayCutoutMode`). Watchdog `render_cnt=2` đang ở trong `nativeRender() #1` khi vừa mở `Blocks_7_0.xmf` (`t=20.57s..32.38s`).
- **Test #22–#23 (Boehm GC 6-Guard `pthread_kill` Bridge + `sem_getvalue` + `SetField`):**
  - Bật `[thr-wait]` theo `g_hf_cfg.debug` + `hf_so_find_by_addr()`; thêm `SetField` slots `104–112` & `154–162` (`UNIMPL=0`).
  - Phát hiện & sửa deadlock stop-the-world của Boehm GC tại `libil2cpp.so+0x5f1e2cc` bằng `pthread_kill` bridge (6 instruction guard, `BH3_GC_START_ACK_OFF=0x0ff8d708`, `SUSPEND_SIG=0x0ff8d70c` → `30`, `RESTART_SIG=0x0ff8d710` → `24`, `ACK_SEM=0x103f3858`) + route `sem_getvalue` về `hf_sem_getvalue`.
  - **PASS:** `[gc] bridge guards OK (6/6)`, `stop-world sig=30 -> sem_post ack`, `start-world sig=24 gate=1`. Đọc xong `Blocks_7_0.xmf` (`9.13 MB`) + `asb.dat` (`16.34 MB`), hoàn thành `nativeRender() #1` (`RAM=1,116/3,285 MB`).
- **Test #24 (`hf_access`/`hf_opendir` fallback):**
  - Bổ sung `bh3_try_resources_fallback` cho `hf_access()` và `hf_opendir()` (`source/libc_shim.c`). Cả `Blocks_7_0.xmf` và `asb.dat` mở sạch qua `[io/RES-FB]`. Vẫn còn 2 NRE quản lý (`StreamingAssetBundleManager.LoadAsbList`, `MGLKIKCPLHE`).
  - Xác định nguyên nhân chính dừng ở `nativeRender() #2` (`libunity.so+0x11aa59c` `pthread_cond_wait`): `UnityChoreographer` tạo `HandlerThread` + proxy `JNIBridge.newInterfaceProxy` + `Handler.obtainMessage(0)` + `Message.sendToTarget()` chờ `handleMessage(what=0)` gọi `Choreographer.getInstance()`.
- **Test #25–#26 (`JNIBridge` + `HandlerThread` + `Choreographer` + Intern `FindClass`/`GetMethodID`):**
  - Test #25: capture `JNIBridge.invoke`, thêm background `HandlerThread` queue (với `hf_install_bionic_tls`), intern `Bh3JniId`, xử lý `newInterfaceProxy`, `obtainMessage(int)`, `Message.what`, `Message.sendToTarget`, `getLooper`, `Choreographer.getInstance`, `CallLongMethod*` (slots 52–54). Phát hiện `libunity.so+0x58fe44` gọi `IsSameObject` (slot 24) để so khớp `Class` object.
  - Test #26: intern `jni_FindClass` → **`UnityChoreographer` unblocked 100%!** (`handleMessage(what=0)` → `Choreographer.getInstance()` → `handleMessage(what=1)` → `postFrameCallback()`). **`dkgles3` bắt đầu render thực sự ở 30.09 FPS (`33.23 ms` VSync), 1,461+ frames, `draws=1,442+`, `RAM=1,148/3,285 MB`, `VRAM=21/128 MB`, `0` crash!**
  - Dump thêm 2 blit shader (`813d05e47e66eba7` VS + `ecc7359ef49b5e21` FS) → tổng `184/184` (`100.00%`, `FAIL=0`), rebuild `shaders.dkpack` (`0.33 MB`, `186` DKPKv4 entries).
- **Test #27 (186-entry `shaders.dkpack`):**
  - **`miss_sh=0`!** Tam giác xám/đen chéo do fallback shader biến mất hoàn toàn. Màn hình hiện tại đen sạch với 2 draw/frame (`fbo=1` 6 verts → `fbo=0` 3 verts, `30.09 FPS`, `719+` frames trong 45s, `RAM=1,148/3,285 MB`, `VRAM=21/128 MB`, `comp=7 raw=28 t3d=2`, `0` crash).
- **Test #28–#30 (`hf_access` `.apk!`, `apkfs_list_dir`, SW ETC2 verification):**
  - `hf_access()` hỗ trợ `apkfs_lookup`/`apkfs_has_dir` cho `.apk!assets/...` → xóa sạch `[io/MISS] access(...base.apk!assets/Asb/android)`.
  - Thêm `apkfs_list_dir()` + `AssetManager.list()` (trả về đủ 5 file thật trong `Asb/android`) + `java.lang.reflect.Array.get`/`getLength`.
  - Xác nhận `DRAW #0` là Unity `UI/Default` vẽ `t0=31` (`376×300` `RGB_ETC2`, `nz=16,839..19,766`, `bright=13,454..15,195` — logo thật!) lên `fbo=1`; `DRAW #1` là screen blit `fbo=1 → fbo=0` (`sh_813d05e47e66eba7_vs.glsl` + `sh_ecc7359ef49b5e21_fs.glsl`).
- **Test #31 (Fix macro I/O trong `tools/build_bh3_dksh_pack.py` — HIỂN THỊ LOGO `miHoYo` ĐẦU TIÊN!):**
  - **Root cause màn hình đen:** `transpile_ue4_glsl()` chỉ nhận `in`/`out` trực tiếp nên bỏ sót `#define ATTRIBUTE_IN in`, `VARYING_IN`, `VARYING_OUT`, `DECLARE_FRAG_COLOR` trong blit shader của Unity → `attribs: []` → tam giác blit sụp về `(0,0,0,1)`.
  - Mở rộng object-like I/O macros trước khi parse (`location=0` cho `vertex`, `location=12` khớp `texCoord` giữa VS/FS, `location=0` cho `fragColor`), rebuild `shaders.dkpack` (`184/184 OK`, `186` entries, `0.33 MB`).
  - **Kết quả:** Logo **`miHoYo — TECH OTAKUS SAVE THE WORLD`** hiển thị sắc nét trên 100% native `deko3d` (`30.08 FPS`, `33.24 ms`, `miss_sh=0`, `RAM=1,148/3,285 MB`, `VRAM=28/128 MB` SW ETC2, `0` crash)!
- **Test #32 (Khôi phục HW ETC2 + dọn debug spam, 60s):**
  - Khôi phục Tegra X1 **hardware ETC2** (`w >= 64 && h >= 64`) và slim `[dkgles3/DRAW]`.
  - **PASS:** Logo **`miHoYo`** sắc nét y hệt SW ETC2 ở **`30.10 FPS` (`33.22 ms`, `1,585+` frames)**, **`comp=7`**, tiết kiệm 7 MB VRAM (**`VRAM=21/128 MB`**, `RAM=1,148/3,285 MB`, `miss_sh=0`, `0` crash).
- **Test #33 (`Object.getClass()`, in-memory `SharedPreferences`, `Choreographer.doFrame` 60 Hz):**
  - Cả 3 đều chạy sạch: `[jni/prefs]` ghi đúng `Screenmanager Resolution Width=1280`, `multi_language=1`, `unity.player_session_count='1'`; `[jni/choreo] doFrame #1..#3` dispatch liên tục 60 Hz không lỗi (`0` `NoSuchMethodError`, `0` crash, `29.82 FPS`, `33.54 ms`, `RAM=1,148/3,285 MB`, `VRAM=21/128 MB`).
  - `MoleMole.StreamingAssetBundleManager.LoadAsbList` vẫn NRE sau khi mở `Blocks_7_0.xmf` và `asb.dat` (nguyên nhân: `AssetManager.open` cắt file về `511 B`).
- **Test #34 (Streaming `java/io/InputStream` — xóa sạch `LoadAsbList` NRE + `+79` shader):**
  - Bổ sung `stream_fp`/`stream_size`/`stream_pos` vào `Bh3JniObj` và triển khai `available`/`read`/`read([B)`/`read([BII)`/`skip`/`close` trong `source/bh3_unity_boot.c`.
  - Đọc trọn `9,368,655 B` `Asb/android/Blocks.xmf`, hết hoàn toàn lỗi `LoadAsbList` NRE, load bundle `.wmv` qua `[io/RES-FB]`, vào tới init Wwise (`libAkSoundEngine.so`, non-fatal `Wwise: Android initialization failure`).
  - Dump thêm `+79` shader mới (`184 → 263`); rebuild `shaders.dkpack` đạt **`263/263 OK (100%, FAIL=0)`**, `265` DKPKv4 entries (`0.43 MB`).
  - Crash cuối lượt tại `libulua.so+0x15545c` (`MsPdNoCVd0YqDkXXI6K`, opcode `0x00000000`) do chưa chạy `DT_INIT` (`0x7b238`) và `hf_dlsym` ưu tiên `dkgles3` noop trước export `glIbc0xgLxH2Y`.
- **Tests #35–#38 (`libulua.so` `DT_INIT` + `CodeMemory` `mmap`/`mprotect` + `hf_dlsym` `"gl*"` + tối ưu I/O/log):**
  - Bổ sung parse/chạy `DT_INIT` (bỏ qua `libil2cpp.so` đã pre-decrypt) và `hf_so_exec_mmap`/`mprotect`/`munmap` (`CodeMemory` dual-path Switch HW / Ryujinx + `HfSoModule` `mprotect` cho Switch HW) trong `source/so_util.{h,c}`, nối vào `source/libc_shim.c` và `source/bh3_svc.c` (syscalls `215`/`222`/`226`).
  - Đảo ưu tiên `hf_dlsym()` trong `source/hf_imports.c` để kiểm tra export `.so` trước khi gọi `dkgles3` đối với tên bắt đầu bằng `"gl"`.
  - Cache `Choreographer$FrameCallback` + `doFrame` trong `bh3_handler_thread_fn`, bỏ `fflush` từng dòng 30s đầu trong `source/hf_log.c`, throttle log `dlsym [shim]`, bật lại `svc #0` patch cho `libulua.so` `PT_LOAD[3]`, thêm `setvbuf 64 KB` cho `base.apk` + counter `io=[rd=... mb=...]` trong watchdog.
  - **Test #38 PASS:** Boot thẳng tới `present #0` sau `30.1s` (hết stall 36s), `libulua.so` `DT_INIT` chạy sạch (`MsPd=0x7801b745c`, `glIb=0x7801b746c` — branch thunk ARM64 thật trong `PT_LOAD[3]`), `dlsym(glIbc0xgLxH2Y) -> [so]`, `miss_sh=0`, `RAM=1,254/3,285 MB`, logo `miHoYo` sắc nét.
  - Crash mới tại `strncpy` (`LR=libunity.so+0x647060`) do `inet_ntoa` đang trả `-1` (`hf_stub_neg1`).
- **Tests #39–#41 (Pure-C `inet_*`/DNS + in-RAM `shaders.dkpack` + **`present #1` 27 draws / 19 FBOs!**):**
  - Cài đặt đầy đủ Bionic-ABI `inet_addr`, `inet_aton`, `inet_ntoa`, `inet_ntop`, `inet_pton`, `gai_strerror`, `gethostbyaddr`, `gethostbyname`, `getaddrinfo`, `freeaddrinfo`, `getnameinfo` trong `source/hf_imports.c` (giữ thứ tự alphabet `kHfImports[]`) + log `ip:port` trong `hf_connect()`.
  - RAM-cache toàn bộ `shaders.dkpack <= 16 MB` trong `source/dkgles3/dk_shaders.c` → **`indexed 265 DKPKv4 shaders in 20 ms (in-RAM=0.43 MB)`**.
  - **Test #41 PASS qua `inet_ntoa`:** Init `InControl (version 1.7.1 build 9323)`, render **`present #0` (2 draws, `img=24/128 MB`)** và **`present #1` (27 draws, `fbo=19/1024`, `img=52/128 MB`, `comp=18 raw=59`, `miss_sh=0`, `0` crash)**!
  - Ghi nhận log không fatal: `MoleMole.MGLKIKCPLHE` NRE (SDK report) và `IOException: Sharing violation` trên `Predownload/Audio/Version.txt` (`WwiseAudioManager.WriteVersionFile`).
  - Sau `present #1` (`t=28.88s`), Unity chủ động dừng sạch (`FMODAudioDevice.stop`, `jni/UNIMPL slot=216`, `ServiceNv Close`, `disableInterfaceProxy`, `sendToTarget(what=2,3)`).
- **Test #42 (`st_ino` FNV-1a fix + Quit hook + JNI slot 216):**
  - Fix `st_ino == 0` trên FAT32 (`bh3_fnv1a64` + `g_bh3_fd_ino[1024]`) trong `source/libc_shim.c` → **xóa sạch `IOException: Sharing violation`** và **game không còn tự gọi `Application.Quit()` nữa** (`[unity/QUIT]` không kích hoạt!).
  - Vào tới `AdTrackManager Init`, `FirebaseManager Start`, và init CRIWARE (`libcri_ware_unity.so` + `libcri_mana_vpx.so`). Crash tại `libcri_ware_unity.so+0x158f84` (`JavaVM* == NULL` do chưa gọi `JNI_OnLoad`). Dump `+1` shader (`263 → 264`).
- **Tests #43–#46 (`JNI_OnLoad` cho CRIWARE & Wwise + `MediaCodec` fallback — **M3 HOÀN THÀNH 100%, 60 FPS!**):**
  - Gọi `JNI_OnLoad(&g_bh3_jvm_ptr, NULL)` cho `libcri_ware_unity.so` (`0x10002`) và `libAkSoundEngine.so` (`0x10006`); trả `NULL` cho `android/media/MediaCodec*` để CRIWARE fallback SW VP9 sạch.
  - **Native `audren` OpenSL ES 1.0.1 bật thành công:** `[opensles] slCreateEngine -> audren=1 (rc=0x0, 48000Hz stereo)` + `CreateAudioPlayer ch=2 rate=48000 bits=16`. (Wwise chỉ còn thiếu path fallback `resources/assets/Audio/GeneratedSoundBanks/Android` trong `bh3_try_resources_fallback`.)
  - Dump thêm `+31` shader mới (`264 → 295`), rebuild `shaders.dkpack` đạt **`295/295 OK (100.00%, FAIL=0)`**, `297` entry DKPKv4 (`0.49 MB`).
  - **Test #46 PASS (65s, 0 crash, `miss_sh=0`):** **`59.70 FPS (16.75 ms)`**, `FIFO: 02.83%`, `1,140+` frames, `89,322` draws (`73–85` draws/frame), **`RAM=1,250/3,285 MB`** (dư > 2 GB), **`VRAM=42/128 MB`**, `comp=31 raw=68`, `fbo=18/1024`.
  - **Visual thật trên native `deko3d`:** Màn hình nền Hyperion Elevator Loading + hộp thoại **`Connection Failure — Failed to connect to the internet. Please check your network settings. [Retry] [Support]`** sắc nét 100% (`MoleMole.<ConnectGlobalDispatchServer>d__126` → `Error code: -1 Backend Initialization Error`). **Sẵn sàng vào M4 (`bh3_vloop` + `server70` Python 3.11 offline)!**

### Slim SD Staging (`tools/stage_sd.py --mode slim --voice jp --prune --skip-apk`) — **PASS** (2026-12-30)
- **Thư mục copy lên thẻ nhớ:** `sdmc:/switch/Honkai-Impact-3rd-nx/` (`958` file, **`20.34 GB`** / `20,830.3 MB`, giảm từ `~30.3 GB` — **tiết kiệm `9.86 GB`**).
- **Đã lược bỏ:** `1,535` file CG `.usm` trong `resources/assets/Video/` (`6.24 GB`, giữ lại `Version.txt` `73 KB` + `53` video UI/intro nhỏ `97.3 MB` trong `base.apk`) và `30` gói voice tiếng Trung `*_CN*.pck` (`3.62 GB`). Đã xác nhận `server70` (`dispatch70.py`, `zipres70.py`) không lỗi khi thiếu `.usm` hoặc `*_CN*.pck`.
- **Giữ nguyên 100%:** `StreamingAsb/android` (`336` file, `11.11 GB`), `assets/Audio` (`49` file: `16` core BGM/SFX/Default `3.71 GB` + `33` gói voice JP `3.87 GB` = `7.58 GB`), `Data/` (`422` file, `549.3 MB`), `server-static/` (`14` file, `99.9 MB`), `base.apk` (`1,533` entries, `644.9 MB`, 100% `STORED`), `lib/` (`23` `.so`, `316.0 MB`), `assets/` (`boot.config` + `global-metadata.dat`, `60.8 MB`), `server70/` (`82` file, `8.4 MB`), `python/` (`20` file, `8.4 MB`).
- **Toàn vẹn & FAT32:** `Wanted: 823 | Actual: 823 | Missing: 0 | Size mismatch: 0 | Extras: 0`. File lớn nhất: `AUDIO_BGM_Default.pck` (`1,008.33 MB` < `4 GB` → **FAT32 PASS**).
- **Tùy chọn nhỏ hơn:** Có thể chạy thêm `tools/stage_sd.py --mode slim --voice none --prune --skip-apk` để bỏ thêm `33` gói voice JP (`3.87 GB`), tổng tiết kiệm `13.73 GB` (`~16.5 GB` toàn bộ thư mục).
- **Dung lượng ổ đĩa sau staging:** `E:` còn `57.42 GB` trống; `C:` giữ nguyên `13.49 GB` trống.

### M3 Tests #8–#10 (Unity `2017.4.18f1` Lifecycle Bring-Up) — **IN PROGRESS** (2026-12-30)
- **Test #8:** Chạy `initJni` → `nativeRecreateGfxState(0, surface)` → `nativeResume` → `nativeFocusChanged(1)` → `nativeRender() #0`, log `GetMethodID('com/unity3d/player/UnityPlayer', 'initializeGoogleAr', '()Z')`, văng ở `strlen(NULL)` (`LR=libunity.so+0xe8bec8`).
- **Test #9:** Thêm `bh3_strlen_safe()` trong `hf_imports.c` và fallback string cho `jni_GetObjectField`. Unity in ra `SystemInfo DeviceModel =  , CPU = ARM64 FP ASIMD AES, Cores = 3, Memory = 2304mb`, `big.LITTLE: 3 big`, `ApplicationInfo  version  build <unknown>`, `Built from '' branch, Version '2017.4.18f1 (0)', Build type 'Release', Scripting Backend 'il2cpp'`. Crash ở `PC=libunity.so+0x58f20c` (`GetJNIEnv()`), `LR=libunity.so+0x1196ff0`, `VA=0x0`.
- **Test #10:** Build `Honkai-Impact-3rd-nx.nro` (`1.81 MB`) với các slot JNIEnv mảng/`UTF-16`/`*A`/`*V` mới trong `bh3_unity_boot.c`. Vẫn tái hiện crash `PC=libunity.so+0x58f20c`, `LR=libunity.so+0x1196ff0`, `X[8]=libunity.so+0x1d8f000`, `X[19]=0x08108310`, `X[17]=0xd6`. Ghi nhận `JNI_OnLoad` lưu `JavaVM*` tại `0x1f2cbb0`, trong khi `0x58f20c` đọc `*(libunity.so+0x1d8f9d0)` (được ghi duy nhất bởi `0x58f004`). Sẽ tiếp tục xử lý sau khi người dùng copy xong dữ liệu SD.

### M3 Test #7 — **PASS (`libil2cpp.so` + `libunity.so` `init_array` + `JNI_OnLoad`)** (2026-12-30)
- **Đột phá giải mã `libil2cpp.so` (pure-C bit-exact, ~34 ms, không cần chạy `libanort.so` `init_array`):**
  - Với 3 section trong `#U#I#N#F#P#A#F#` (`0x103fc114`, stride `0x2c`: `.rodata@0x30970d0`, `.text@0x5876380`, `il2cpp@0x5f5bfcc`):
    1. `align_off = ALIGN_UP(va, 0x1000) - va`
    2. XOR `[0 .. align_off)` với `0x70`
    3. Từ `p = align_off`, mỗi block `0x2000`: XOR `[p .. p + 0x1000)` với `0x70`, bỏ qua `0x1000` tiếp theo
    4. XOR phần đuôi `[p .. sz)` với `0x70`
  - **Đối chiếu CRC32 3/3 bit-exact:** `.rodata`=`0x9bed23dd` (`global-metadata.dat` khôi phục), `.text`=`0x835dd528` (`67,829` `ret`, `0` `ret70`), `il2cpp`=`0x0fa74920` (`491,501` `ret`, `0` `ret70`).
  - `.dynstr`: gọi `libanort.so` `g_acf_array[27]` (`acf[27] returned 1`, khôi phục `'cf_gjlns_hfyhm' → 'xa_begin_catch'`).
  - Kết quả thực tế trên Ryujinx: `insn@5f27d34: 0xd9cd0b8d → 0xa9bd7bfd`!
- **Kết quả nạp & khởi tạo 11/11 `.so`:**
  - `unresolved=0` trên cả 11 module; toàn bộ `svc #0` được trampoline (`libil2cpp`: `8`, `libunity`: `51`, `libanort`: `11`, `libulua`: `3`, `libassetnativeplugin`: `1`).
  - `libil2cpp.so`: **`11/11` `init_array` ctors PASS**.
  - `libunity.so`: **`392/392` `init_array` ctors PASS**.
  - **`libunity.so JNI_OnLoad` trả về `0x10006`!**
  - RAM sau khi nạp cả 11 `.so` + `deko3d`: chỉ **`548 / 3,285 MB`** (còn **`2,737 MB` trống**!).
- **Bảng `UnityPlayer` `RegisterNatives` (18 hàm, Unity `2017.4.18f1`):**
  - `initJni(Landroid/content/Context;)V`, `nativeDone()V`, `nativePause()Z`, `nativeRecreateGfxState(ILandroid/view/Surface;)V`, `nativeRender()Z`, `nativeResume()V`, `nativeLowMemory()V`, `nativeFocusChanged(Z)V`, `nativeSetInputString(Ljava/lang/String;)V`, `nativeSoftInputClosed()V`, `nativeSoftInputCanceled()V`, `nativeSoftInputLostFocus()V`, `nativeInitWebRequest(Ljava/lang/Class;)V`, `nativeInjectEvent(Landroid/view/InputEvent;)Z`, `nativeUnitySendMessage(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V`, `nativeIsAutorotationOn()Z`, `nativeMuteMasterAudio(Z)V`, `nativeRestartActivityIndicator()V`.

### M2 Smoke Test #2 — **PASS** (2026-12-30)
- **NRO:** `switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro` (`1.26 MB`, 100% native `deko3d`, NACP UTF-8 verified: `Honkai Impact 3rd` / `Bánh Mì` / `1.0`, `resources/icon_256.jpg` `256×256` baseline JPEG).
- **Ryujinx Portable (trên `E:`):** `ryujinx/portable/` (junction `bis` → `E:\!port\sekiro\ryujinx\portable\bis`, `Config.json` với `preferred_gpu=""`, `check_updates_on_start=false`, `logging_enable_debug=true`).
  - *Lưu ý Test #1:* Chạy `UserProfile` (`%APPDATA%\Ryujinx\Config.json`) bị kẹt Vulkan với `preferred_gpu=0x1002_0x73FF` trước khi vào `main()`. Đã chuyển sang `-r ryujinx/portable` chạy mượt 100%.
- **Kết quả thực tế:**
  - `startup.png` (`1280×720`) hiển thị **`4.03s`** (`494.7ms → 4525.9ms`), sau đó bàn giao `NWindow` sạch cho `deko3d`.
  - `[dkgles3] NATIVE DEKO3D READY: 1280x720 swapchain=2 images=128MB data=32MB code=16MB shaders=0`
  - `EGL=1.5 GL_RENDERER='Maxwell NX (dkgles3)' GL_VERSION='OpenGL ES 3.2 dkgles3 1.0'`
  - Frame `#1`, `#60`, `#120`, `#180`, `#240` ổn định (`16.4–16.8 ms`, `RAM=225/3285 MB`, `VRAM=11/128 MB`, `0` crash).
  - Logs sinh đủ: `config.txt`, `logs/runtime.log`, `logs/perf.csv`, `logs/shader_miss.log`; không có `crash.log`.

### Tests #47–#92 & Final Switch Overlay Build (`BM/`) (2026-12-31 → 2027-01-01)
- **Bulk offline shader extraction (`tools/extract_all_bh3_shaders.py` + `tools/build_bh3_dksh_pack.py`):**
  - Giải mã `mr0k` từ `libunity.so` + quét toàn bộ `base.apk` và `333` gói `StreamingAsb/android/*.wmv`.
  - Pack thành **`shaders.dkpack` DKPKv4 (`8,123` shaders, `31.79 MB`)** + `files/hot_shaders.dkcache` (`606` shader nóng, `1.19 MB`) → **`miss_sh=0`, `shader_miss.log=0 B`** từ màn hình Title đến live 3D combat Stage `1-5`.
- **CN Voice Stubs (tiết kiệm `3.62 GB`, bỏ hoàn toàn hộp thoại tải gói HD):**
  - Giữ đầy đủ `75` dòng `files/assets/Audio/GeneratedSoundBanks/Android/Version.txt` (`4,326 B`) và tạo **`30` file stub Wwise AKPK `.pck` hợp lệ (`60 B`/file)** cho toàn bộ gói `*_CN*.pck` (giữ nguyên toàn bộ gói JP + toàn bộ `1,535` CG `.usm` trong `BM/`).
- **Sửa vòng lặp poll 1 Hz của `server70`:**
  - `server70/player_state.py`: `STAMINA_LOCK = 168` (khớp Lv.88 `max_stamina = 168`), `'stamina_recover_left_time': STAMINA_RECOVER_SECONDS` (`360`).
  - `server70/block2_70.py`: `FAR_FUTURE = WEEKDAY_END = 2082758400` (tránh tràn `INT32_MAX`).
  - Kết quả: `GetMainDataReq` giảm từ `~59` → `1`, `GetShopListReq` giảm từ `~57` → `2`, RAM menu phẳng ở `2,231 MB`.
- **Vá crash `Monitor::TryEnter` con trỏ rác & weather HTTP spam:**
  - `source/so_util.c` + `source/bh3_svc.{h,c}`: patch `libil2cpp.so + 0x5ec8bf8` → cave `0x5876100` (`4/4` guards OK), CAS xóa `obj->monitor == 0x1` trước khi vào `Monitor::TryEnter`.
  - `source/bh3_unity_boot.c`: short-circuit `/game_weather/` trả `200 OK` `{"retcode":0,"data":{}}`.
- **Vá NRE/OOM Stage `1-5` (`block9_70.py` & `block7_70.py`):**
  - Nguyên nhân: team mặc định `[2001, 3701, 1411]` chứa DLC avatar `1411`; `block9_70.py` seed 33 talent ở `level=5` vượt max Excel → `116× NullReferenceException` trong `DLCAvatarDataItem.GetTalentValue` gây leak `+35 MB/s` (OOM `3,207 MB`).
  - Fix: `_dlc_defaults()` trả `{"talents": [], "equip_talents": []}`, `_scdlc_defaults()` đặt `"talent_level": 1`, xóa bảng `dlc_avatars` cũ trong `save/player.sqlite3`.
  - **Kết quả Test #91 (298s, Ryujinx Vulkan):** Vào **live 3D Stage `1-5` combat** (`28.31–29.7 FPS`, `33.1–35.3 ms`, `FIFO: 03.52%`, `RAM=2,485/3,285 MB`, `VRAM=115–123/128 MB`, `miss_sh=0`, `0` crash).
- **Chẩn đoán & vá lỗi texture Valkyrie Stage `1-5` (Keqing `2001` & Sirin `3701`):**
  - Kiểm tra bundle `.wmv` gốc cho thấy mọi texture **bị nhiễu** đều là **`1024×1024` ETC2 (`>=512 KB`)** (Sirin Hair/Body/LightMap, Keqing Body), trong khi mọi texture `<=512×512` (Keqing Hair, Sirin Face/Eye) sạch 100% dù cùng shader `RIM_GLOW`.
  - `source/dkgles3/dk_resources.c`: đổi `is_small_etc2_gl_fmt()` → `should_sw_decode_etc2()` để software-decode ETC1/ETC2/EAC `<64px` **và** `>=1024px` (`<=4 MB` RGBA8); bỏ shortcut dùng chung `g_dk.pbo_scratch` cho PBO `>=512 KB` (chỉ giữ làm OOM fallback).
  - `source/dkgles3/dk_internal.h`: tăng `DK_IMAGE_POOL_SIZE` từ `128 MB` → **`160 MB`**.
  - **Test #92 (OpenGL backend do Ryujinx host Vulkan crash `Window.CreateSwapchain()` `0xC0000005`):** Chạy `296.3s`, log `[dkgles3/COMP512]` xác nhận texture `1024×1024` ETC2 đi đúng nhánh `sw=1`, `pbo=0`, `miss_sh=0`, `drop=0`, `pools=1`, `img=141/160 MB` peak (`56/160 MB` sau đó), `RAM=2,234/3,285 MB`, `0` crash. (Người dùng yêu cầu dừng test Ryujinx để test trực tiếp trên Switch thật.)
- **Dọn dẹp & tối ưu bản build Switch cuối (`Honkai-Impact-3rd-nx.nro`, `2,062,054 B` / `1.97 MB`, 0 lỗi):**
  - Gỡ log chẩn đoán tạm `[dkgles3/COMP512]` trong `source/dkgles3/dk_resources.c`.
  - Sửa đếm đôi FPS trong `perf.csv`/HUD: bỏ `hf_perf_begin_frame()` & `hf_perf_end_frame(0,0,0,0,0)` dư thừa trong `source/main.c` (chỉ giữ tại `dk_eglSwapBuffers`).
  - Gate các log `[jni]`/`[jni/refl]` trong `source/bh3_unity_boot.c` và `[dl] dlsym` (symbol đã resolve) trong `source/hf_imports.c` theo `g_hf_cfg.log_jni` (`0` mặc định, vẫn giữ log khi `NULL`).
  - `server70/gateway70.py`: thêm `FinishPlotReq (1378)` → `FinishPlotRsp (1379)` (`retcode=0`) trong `SIMPLE_LOBBY_ACKS` và bỏ log `[TCP:UNHANDLED]` cho `UpdateAvatarTeamNotify (49)`.
  - Đã xóa `files/auto_tap.txt` và khôi phục `ryujinx/portable/Config.json` về `"graphics_backend": "Vulkan"`.
- **Gói port-only `BM/` đã dọn sạch data game & đồng bộ sẵn cho Switch (`E:\!port\Honkai Impact 3rd\BM\switch\Honkai-Impact-3rd-nx\`):**
  - **`219` file, `1.06 GB` (`1,084.69 MB`)**, file lớn nhất `base.apk` (`644.87 MB`, **FAT32 OK**). Đã xóa `files/assets/Video/` (`1,536` file, `6.39 GB`) và `files/Data/` (`Verify.txt`) vì dữ liệu game người dùng đã copy sẵn trên SD.
  - Bao gồm: `Honkai-Impact-3rd-nx.nro` (`1.97 MB`), `shaders.dkpack` (`30.31 MB`), `config.txt`, `startup.png` (`1.71 MB`), `base.apk` (`644.87 MB`), `lib/` (`24`, `322.81 MB`), `python/` (`68`, `12.21 MB`), `server70/` (`82`, `8.44 MB`, sạch `__pycache__`), `assets/` (`2`, `60.79 MB`), `resources/server-static/` (`5` file patch, `0.29 MB`), `files/` (`33` file, `1.28 MB`: `hot_shaders.dkcache`, `.dkpack_stamp`, `Audio/.../Version.txt` + `30` stub `*_CN*.pck` `60 B`/file), và các thư mục rỗng `save/`, `logs/`, `cache/`.
  - Kiểm tra: `0` `.usm`, `0` `.pck` CN thật, `Bad/junk=[]`, không có `auto_tap.txt`, không có `.pyc`/`__pycache__`, không có save/log cũ.

### Real Nintendo Switch Hardware Test #1 & Fix (`ProcessCodeMemory` W^X `mprotect` Crash) (2027-01-01)
- **Kết quả chạy thật trên Switch (`E:\!port\Honkai Impact 3rd\BM\runtime.log`, `crash.log`):**
  - `TotalMem=3189 MB`, `AppletType=0` (Title Override), `clocks init ok (orig CPU=1020 MHz GPU=307 MHz, oc_mode=1)`.
  - `startup.png` (`1280×720`) hiển thị `4.0s`, bàn giao `NWindow` sạch cho native `deko3d`.
  - `indexed 8123 DKPKv4 shaders in 15 ms`, `preloaded 675 hot shaders (1307 KB) in 34 ms`, **`NATIVE DEKO3D READY: 1280x720 swapchain=2 images=160MB data=32MB code=16MB shaders=677`**.
  - `base.apk` (`644.87 MB`, `1533` STORED entries) mở trong `56 ms`.
  - **Cả 12 `.so` nạp qua `ProcessCodeMemory` (`unresolved=0`)**; `libil2cpp.so` (`11/11` ctors, `4/4` `Monitor::TryEnter` + `GC_dont_gc` guards OK), `libunity.so` (`392/392`), `libassetnativeplugin.so` (`2/2`), `libenet.so` (`1/1`), `libcri_mana_vpx.so` (`1/1`), `libAkSoundEngine.so` (`184/184`) **PASS 100%**.
- **Nguyên nhân crash trên phần cứng thật (`9.2s`, `libulua.so DT_INIT @ +0x7b238`):**
  - `[so_mprotect] libulua.so+0x284000..+0x82f000 prot=0x7 rc=0x00000000` → **`esr=0x9200004f` (Data Abort on WRITE, L3 permission fault)** tại `far = libulua.so+0x812d70` (`pc = memmove`, `lr = libulua.so+0x7b690`).
  - **Lỗi 1 (W^X `prot=0x7`):** `source/so_util.c` kiểm tra `(prot & 4)` trước `(prot & 2)`, khiến yêu cầu `PROT_READ|PROT_WRITE|PROT_EXEC` (`0x7`) từ packer Tencent (`libulua.so` `@ 0x7b5d0`, `libtersafe2.so` `@ 0x1b238`) bị map thành `Perm_Rx` thay vì `Perm_Rw`.
  - **Lỗi 2 (HOS `AliasCode` ↔ `AliasCodeData`, `rc=0x0000d401`):** Trên Horizon OS thật, `svcSetProcessMemoryPermission(..., Perm_Rw)` chuyển trang sang `MemoryState_AliasCodeData`, sau đó mọi lệnh `svcSetProcessMemoryPermission` trực tiếp đều bị từ chối với `0xd401` (`InvalidCurrentMemory`) — bao gồm cả lúc packer gọi `mprotect(unpacked_text, prot=0x5)` (`libulua.so+0x7aa58`) để chuyển `PT_LOAD[3]` từ `RW` về `RX` trước khi chạy inner ctor (`7b380: bl 7b01c`).
- **Cách sửa trong `source/so_util.c`:**
  - Thêm `patch_svc_and_cntvct_range()` và `switch_reprotect_code_range()`:
    - Ưu tiên `(prot & 2)` → `Perm_Rw` (kể cả khi `prot=0x7`) trong cả `hf_so_exec_mmap()` lẫn `hf_so_exec_mprotect()`.
    - Dùng `svcQueryMemory()` chia theo từng subrange quyền thực tế: nếu trang đã đúng quyền (`Perm_Rw`/`Perm_Rx`) thì bỏ qua an toàn; `target_perm == Perm_R` trên `AliasCodeData` (`Perm_Rw`) giữ nguyên trả `0` (tránh lỗi `0xd401` cho ELF RELRO).
    - Khi chuyển `Perm_Rw` (`AliasCodeData`) → `Perm_Rx` (`AliasCode`): kiểm tra an toàn không unmap `caller_pc`, patch `svc #0` / `cntvct_el0` mới giải nén khi còn ghi được, `armDCacheFlush`, rồi `svcUnmapProcessCodeMemory` → `svcMapProcessCodeMemory` → `svcSetProcessMemoryPermission(..., Perm_Rx)` → `armICacheInvalidate` (bảo toàn 100% nội dung trong backing RAM `mod->load_base` / `em->backing`).
    - Áp dụng đồng bộ cho cả đường `!em` (`HfSoModule`) và `em != NULL && !em->used_codemem` (`exec_mmap`), giữ `g_exec_mmap_mtx` khóa xuyên suốt thao tác unmap/map.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi/cảnh báo — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,062,054 B` / `1.97 MB`, `2027-01-01 09:06`). Chờ người dùng test lại trên Switch thật.

### Real Nintendo Switch Hardware Test #2 & Fix (`prot=0x7` W^X Toggle `RW -> RX`) (2027-01-01)
- **Kết quả từ [crash.log](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/logs/crash.log) & [runtime.log](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/logs/runtime.log):**
  - Không thiếu file nào (`startup.png`, `8,123` shader DKPKv4, `675` hot shader, `base.apk`, cả `12/12 .so` nạp sạch).
  - Lỗi `memmove` write fault đã **hết hoàn toàn** — cả **6/6** lệnh `[so_mprotect]` trong `libulua.so` đều trả `rc=0x00000000` và giải nén thành công.
- **Nguyên nhân crash mới (`type=0x100`, `esr=0x8200000f` — Instruction Abort):**
  - `pc=libulua.so+0x3b6fbc`, `lr=libulua.so+0x7c49c`, backtrace `7a874 -> 79fc0 -> 7b2bc`.
  - Packer của Tencent (`libulua.so` và `libtersafe2.so` giống hệt nhau) gọi `mprotect(..., prot=0x7)` **2 lần** trên `PT_LOAD[3]`:
    1. Lần 1 (`7b5d8`, trước `memmove`): `0x284000..0x82f000` đang `Perm_Rx` → cần chuyển sang **`Perm_Rw`** để giải nén.
    2. Lần 2 (`7b6ec`, sau `memmove`/`memset`): `0x284000..0x7cc000` đang **`Perm_Rw`** → thiết lập quyền `.text` bên trong (`p_flags | PROT_WRITE = 0x7`), sau đó relocate `.data`/`.got` (`0x7cc000..0x813000`, `RW`) và **nhảy thẳng vào inner `DT_INIT_ARRAY` (`libulua.so+0x3b6fbc`) trước khi `7a980` gọi `mprotect(..., prot=0x5)`**.
  - Vì bản vá #1 map mọi `prot=0x7` thành `Perm_Rw`, vùng `0x284000..0x7cc000` vẫn không thực thi được → Instruction Abort.
- **Cách sửa trong [so_util.c](file:///e:/!port/Honkai%20Impact%203rd/source/so_util.c):**
  - Trong `hf_so_exec_mprotect()` (cả đường `!em` `HfSoModule` lẫn `em != NULL` `exec_mmap`), khi `(prot & 6) == 6` (`PROT_WRITE | PROT_EXEC`):
    - Đường `!em`: query `svcQueryMemory` tại `pg_addr`; nếu đang `Perm_Rw` thì toggle sang **`Perm_Rx`** (trigger `patch_svc_and_cntvct_range` + `Unmap/Map/SetPerm(Perm_Rx)`), ngược lại chuyển sang `Perm_Rw`.
    - Đường `em != NULL`: toggle `want_x = em->is_x_page[first_pg] ? 0 : 1`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi/cảnh báo — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,062,054 B` / `1.97 MB`, `2027-01-01 09:10:56`).

### Real Nintendo Switch Hardware Test #3 & Fix (Pre-ctor W^X Commit Trampoline) (2027-01-01)
- **Kết quả từ [crash.log](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/logs/crash.log) & [runtime.log](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/logs/runtime.log):**
  - `switch_reprotect_code_range` **hoạt động 100% trên Switch thật**: `[so_mprotect] libulua.so+0x284000..+0x7cc000 prot=0x7 -> RX (remap=1) rc=0x00000000`.
- **Nguyên nhân crash mới (`type=0x101`, `esr=0x9200004f` — write fault tại `libulua.so+0x78db8`, `far=libulua.so+0x2eaf28`):**
  - Packer của Tencent (`libulua.so` và `libtersafe2.so` giống hệt nhau) chạy 3 bước liên tiếp **không gọi `mprotect` ở giữa**:
    1. `7b6ec` (`1b6ec`): `mprotect(0x284000..0x7cc000, prot=0x7)`
    2. `79f60: bl 7a590` (`19f60: bl 1a590`): **giải mã tại chỗ** trên `0x284000..0x7cc000` (cần **`RW`** — gây lỗi ghi ở Test #3 khi toggle sớm sang `RX`)
    3. `79fa4: bl 7a6d8` (`19fa4: bl 1a6d8`): relocate inner ELF (cần **`RW`**)
    4. `79fbc: bl 7a7d0` (`19fbc: bl 1a7d0`): **chạy inner `DT_INIT_ARRAY`** trong `0x284000..0x7cc000` (cần **`RX`** — gây lỗi thực thi ở Test #2 nếu để `RW`)
- **Cách sửa trong [so_util.h](file:///e:/!port/Honkai%20Impact%203rd/source/so_util.h) & [so_util.c](file:///e:/!port/Honkai%20Impact%203rd/source/so_util.c):**
  - Thêm `rwx_pending_start` / `rwx_pending_end` vào `HfSoModule`.
  - Giữ `prot=0x7` ở `Perm_Rw` (để `memmove`, `7a590` giải mã tại chỗ và `7a6d8` relocation chạy sạch) và ghi lại vùng `rwx_pending`.
  - Patch có guard (`0x94000205` @ `bl_va`, `0xAA1503E1` @ `bl_va - 8`) lệnh `bl 7a7d0` tại `libulua.so+0x79fbc` và `libtersafe2.so+0x19fbc` nhảy vào trampoline 56 B ở `mod->svc_cave_va + 0x100`.
  - Trampoline gọi `hf_so_commit_rwx_to_rx(caller_pc)` chuyển vùng `rwx_pending` từ `Perm_Rw` → `Perm_Rx` (`remap=1`, vá `svc #0`/`cntvct_el0`, flush D-cache, invalidate I-cache), rồi tail-branch về hàm `7a7d0` / `1a7d0` gốc.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi/cảnh báo ở `so_util.{h,c}` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,062,054 B` / `1.97 MB`, `2027-01-01 09:15:06`).

### Real Nintendo Switch Hardware Test #4 (Boot Thành Công **60 FPS**!) & Fix `server70` SQLite + Tối ưu Boot (2027-01-01)
- **Kết quả chạy thật trên Switch (`switch/Honkai-Impact-3rd-nx/logs/{runtime,server70}.log`, `perf.csv`):**
  - Pre-ctor W^X commit trampoline hoạt động 100% cho cả `libulua.so` (`+0x284000..+0x7cc000 -> RX remap=1 rc=0x0`) và `libtersafe2.so` (`+0x224000..+0x6a9000 -> RX remap=1 rc=0x0`).
  - Vào màn hình Hyperion Elevator **0 crash**, **`60.0 FPS (16.5 ms)`** ổn định (`2,467+` frame), `miss_sh=0`, `shader_miss.log=0 B`, **`RAM=1,428/3,189 MB`**, **`VRAM=66/160 MB`**, `audren` Wwise PCM callback hoạt động.
- **Lỗi 1 — Hộp thoại *Connection Failure* (`connect 127.0.0.1:8081 refused`):**
  - `server70.log` báo `sqlite3.OperationalError: disk I/O error` tại `player_state.py:175`.
  - Nguyên nhân: Trên Horizon OS `fsdev` (`sdmc:`), `stat()` mở handle thứ 2 lên `save/player.sqlite3` đang mở ghi (`fd=11`) bị từ chối (`TargetLocked` → `[io/MISS]`), cộng thêm SQLite `journal_mode=DELETE` tạo/fsync/xóa `-journal`.
  - **Sửa 2 lớp:**
    - [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c): thêm bảng theo dõi 64 FD mở ghi (`bh3_wfd_*`); `hf_stat()` fallback sang `fstat(wfd)` và `hf_access()` trả `0` khi path đang mở ghi.
    - [bh3_server70.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_server70.c): thêm wrapper `_NxSharedConn` + `_nx_connect` (giữ 1 kết nối ghi duy nhất với `PRAGMA journal_mode=MEMORY`, `PRAGMA synchronous=OFF`, `PRAGMA temp_store=MEMORY`, khóa `threading.RLock()`).
- **Lỗi 2 — Boot chậm ~65s trên Switch thật:**
  - [main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c), [bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c), [hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c): bật `nx_clocks_set_boot_boost(1)` (`1785 MHz` CPU) ngay từ đầu boot, re-apply trong watchdog/sau splash/sau preload, hạ ngưỡng tắt boost về frame `180` và re-sample clock thực vào `perf.csv`.
  - [bh3_server70.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_server70.c): bỏ `PYTHONDONTWRITEBYTECODE=1` để cache `.pyc` cho các lần mở sau.
  - [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c): fallback `il2cpp/Metadata/global-metadata.dat` → `assets/global-metadata.dat` (tránh trích xuất lại từ `base.apk`) và short-circuit đọc `UnityShaderCache/*` (tránh ~40 lần `fopen` hụt trên SD).
  - [so_util.c](file:///e:/!port/Honkai%20Impact%203rd/source/so_util.c), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c): bỏ `hf_log_flush_all()` sau từng ctor, chỉ flush `so_mprotect` khi `remap > 0` hoặc lỗi, gate `[dl] dlopen(NULL)` theo `g_hf_cfg.log_jni`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi/cảnh báo mới — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,070,246 B` / `1.97 MB`, `2027-01-01 09:34:19`).

### Real Nintendo Switch Hardware Test #5 (Vào Sảnh/Shop!) & Fix Shop Spinner + Boot Speed (2027-01-01)
- **Kết quả chạy thật trên Switch (`switch/Honkai-Impact-3rd-nx/logs/{runtime,server70}.log`, `perf.csv`):**
  - Fix SQLite `sdmc:` hoạt động **100%**: `server70` bind `127.0.0.1:8081` & `16100` ở `24.08s`, đăng nhập mượt, vào tận **Hyperion Bridge, World Map, Shop** với **0 crash**, title **60 FPS**, Bridge/Shop **30 FPS ổn định**, `RAM=2,256/3,189 MB`, `VRAM=138/160 MB`.
- **Ảnh 1 ("Download Resources: About 0MB / About 705MB"):**
  - Không phải lỗi — chọn **Download basic resources (About 0MB ✓)** rồi bấm **Download** để vào ngay (`0 MB` cần tải); `705MB` chỉ là gói phụ/stub tiếng Trung.
- **Ảnh 2 (Shop -> HOT xoay loading mãi):**
  - `server70.log` cho thấy client lặp **`GetProductListReq (6706)`** (`[TCP:UNHANDLED]`) cùng các gói `GetCardProductInfoReq (6721)`, `GetContinuousRechargeActivityReq (4167)`, `GetVipRewardDataReq (6717)`.
  - **Sửa:** Inject 12 ACK mặc định `{1: 0}` vào `server70.gateway70.SIMPLE_LOBBY_ACKS` ngay trong [bh3_server70.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_server70.c) (để chỉ cần copy đè `.nro`) và đồng bộ vào [gateway70.py](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/server70/gateway70.py) (`py_compile` PASS).
- **Tối ưu thời gian mở game & load vào sảnh:**
  - [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c): sửa đường dẫn fallback `global-metadata.dat` sang **`assets/bin/Data/Managed/Metadata/global-metadata.dat`** (trước đó sai path nên đọc lại `63.7 MB` từ `base.apk` mất **`18.55s`** mỗi lần mở); nâng `setvbuf` cho `base.apk` từ `64 KB` → **`256 KB`**.
  - [bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c): `bh3_watchdog_fn()` duy trì `nx_clocks_apply_game()` (`1785 MHz`) **mỗi 1 giây** trong 60s đầu (ngăn `sys-clk` kéo xung về `1020 MHz`).
  - [hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c): dời ngưỡng tắt `boot_boost` từ frame `180` → **`2100`** (giữ `1785 MHz` suốt `LoadDataAsset`, `CheckStreamingAssetBundle` và lúc load Bridge).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi/cảnh báo mới — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,070,246 B` / `1.97 MB`, `2027-01-01 09:45:35`).

### Real Nintendo Switch Hardware Test #6 Fix (`_gw70.CMD` & `il2cpp/Metadata` Fallback) (2027-01-01)
- **Lỗi `server70` ("Connection Failure"):** `server70.log` báo `ImportError: cannot import name 'CMD' from 'server70.cmdid70'` (do `cmdid70.py` chỉ xuất `CMD_FULL`, còn `CMD` nằm sẵn ở `gateway70.CMD`). Đã đổi sang `_gw70.CMD` + bọc `try/except` trong [bh3_server70.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_server70.c) và verify thực tế bằng Python **`ACK_VERIFY 12/12 OK`**.
- **Lý do `global-metadata.dat` vẫn mất `16.2s` (`12.4s -> 28.6s`):** Unity `stat("files/il2cpp/Metadata")` (thư mục) **trước khi** đọc file; vì trước đó chỉ fallback file mà chưa fallback thư mục nên Unity bỏ qua và đọc lại `63.7 MB` từ `base.apk`.
  - [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c): thêm fallback thư mục `il2cpp/Metadata` → `assets/bin/Data/Managed/Metadata` và thêm `bh3_mkdir_parents(m)` cho `hf_fopen()` ở mode `"w"`/`"a"` (cho phép Unity cache `files/il2cpp/Resources/*` và `files/il2cpp/etc/*`).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi/cảnh báo mới — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,070,246 B` / `1.97 MB`, `2027-01-01 09:51:38`).

### Real Nintendo Switch Hardware Test #7 Profiling & Major Loading/Anti-Stutter Optimization Pass (2027-01-01)
- **Kết quả Test #7 trên Switch thật (`switch/Honkai-Impact-3rd-nx/logs/{runtime,server70}.log`, `perf.csv`):**
  - Chạy live 3D combat qua cả 2 màn (`7,206+` frame), **0 crash**, `miss_sh=0`, `shader_miss.log=0 B`, ổn định **`29.5–30.0 FPS`** giữa các đợt khựng, `RAM=2,801–2,884/3,189 MB`, `VRAM=217–279/288 MB` (`pools=5..8`).
- **4 điểm nghẽn gốc rễ đo được từ log Test #7:**
  1. **Mở game `59.8s` + "Loading settings" `~57s` (`LoadDataAsset` `78.1s->120.0s` + `frame 392` `30,154 ms` + `frame 393` `6,349.7 ms`):**
     - `hf_fopen()` chỉ `setvbuf(256 KB)` cho `base.apk`; mọi file khác (421 `.unity3d`, `.wmv`, `.dat`, Python, Wwise) dùng `BUFSIZ=1 KB` của newlib; `hf_read()` không có read-ahead cache; `hf_pread()` chỉ cache `<=32 KB` / `64 KB` slot.
     - Toàn bộ phiên chạy bị kẹt ở **`1224/460/1331 MHz`** trong `perf.csv` (HOS/`sys-clk` revert `1785 MHz` sau `63 ms` và chưa gọi `appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad)`).
  2. **Load màn chơi `71.05s` (Stage 1, frame 2705) & `58.84s` (Stage 2, frame 2803):**
     - `should_sw_decode_etc2()` (workaround cũ cho Ryujinx AMD Vulkan) CPU-decode toàn bộ texture ETC2/EAC `>=1024×1024` sang `RGBA8` trên 1 nhân ARM, làm chậm load màn + đội VRAM lên **`279 MB` (`pools=8`)**.
     - `shaders.dkpack` (`31,785,688 B` / `30.31 MB`) vượt ngưỡng RAM cache cũ `16 MB`, phải random seek SD unbuffered (`_IONBF`) cho từng shader mới.
     - `boot_boost` tắt từ frame `2100`, trước khi vào Stage 1 (`2705`) & Stage 2 (`2803`).
  3. **Stutter/khựng `300–1,338.9 ms` trong combat:**
     - `hot_shaders.dkcache` flush đồng bộ vào SD card mỗi 180 frame ngay trong `dk_eglSwapBuffers()` (`363–1,080 ms` spikes).
     - `dkgles_compact_img_pools(3)` chạy mỗi 60 frame khi slack `>=16 MB` (`16 MB` overflow pool yo-yo `240 -> 256 -> 272 -> 240 -> 224 -> 240`), gọi `dkQueueWaitIdle` và copy `8–20 MB` texture giữa combat (`509–1,338 ms`).
     - `server70` truyền `--log-dir` ghi đồng bộ `gateway70.jsonl` (`312.9 KB`) / `dispatch70.jsonl` từng packet lên SD; `hf_perf.c` `fflush(perf.csv)` mỗi 1s; `bh3_unity_boot.c` `hf_log_flush_all()` mỗi 60 frame; `hf_log.c` flush `runtime.log` mỗi 2s.
- **5 nhóm tối ưu đã build vào 1 file `.nro` duy nhất (100% native `deko3d`):**
  1. **`source/dkgles3/dk_shaders.c`:** nâng ngưỡng nạp toàn bộ `shaders.dkpack` vào RAM (`g_pack_v4_ram`) từ `16 MB` → **`40 MB`** (loại bỏ hoàn toàn random seek SD cho shader và `hot_shaders.dkcache` flush stalls; vẫn giữ fallback on-demand nếu `malloc` fail).
  2. **`source/dkgles3/{dk_resources.c,dk_core.c,dk_internal.h}`:** bỏ `large_etc2` trong `should_sw_decode_etc2()` (chỉ SW-decode `<64px`, texture `>=64px` dùng hardware ETC2/EAC native của Maxwell/Tegra X1); nâng `mip_drop` từ `>256` → **`>1024`** để giữ sắc nét `512×512`/`1024×1024`; tăng `DK_IMG_OVERFLOW_SIZE` `16 MB` → **`32 MB`**; giảm tần suất `dkgles_trim_empty_pools(1)` xuống mỗi `120` frame và `dkgles_compact_img_pools(1)` xuống mỗi `300` frame (chỉ khi `img_tot >= 224 MB` và slack `>= 48 MB`).
  3. **`source/libc_shim.{h,c}`, `source/hf_imports.c`:** `setvbuf` **`128 KB`** cho mọi file `fopen("r"/"rb"/"w"/"wb")` (giữ `256 KB` cho `base.apk`); thay `g_pcache` tĩnh `8 MB` bằng block cache hợp nhất **`48 × 256 KB` (`12 MB` lazy heap)** hỗ trợ đọc tới `128 KB` (kể cả cắt qua ranh giới block) dùng chung cho `hf_read()` + `hf_pread()`; theo dõi logical cursor `g_ro_fd`/`g_ro_pos` cho FD chỉ đọc (`0` syscall `lseek(SET/CUR)`), kèm detach/sync an toàn tại `hf_open*`, `hf_close`, `hf_write`, `hf_pwrite`, `hf_dup`, `hf_dup2`, `hf_fdopen` (route mới ở `hf_imports.c:841`), `pcache_invalidate_fd_tagged`.
  4. **`source/nx_clocks.{h,c}`, `source/hf_perf.c`, `source/main.c`:** nâng `NX_SAFE_CPU_HZ` `1224` → **`1581 MHz`**; thêm `nx_clocks_set_fastload()` gọi `appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad)` lúc boot trước frame 1 và tắt về `Normal` + `clkrst` (`1785 MHz` CPU / `460.8 MHz` GPU) ở frame 1; thêm **Dynamic Loading Boost** (`1785 MHz` trong `12s` mỗi khi `frame_ms >= 200 ms`); `nx_clocks_maintain()` trả `int` để `hf_perf.c` re-sample clock thực ngay khi re-apply hoặc `<1500 MHz`.
  5. **`source/bh3_server70.c`, `source/hf_perf.c`, `source/hf_log.c`, `source/bh3_unity_boot.c`:** bỏ `--log-dir` trên `server70` (ngừng ghi đồng bộ `gateway70.jsonl`/`dispatch70.jsonl`, giữ `server70.log` buffer `8 KB`); buffer `perf.csv` `8 KB` + flush mỗi `10s`; chỉ `hf_log_flush_all()` khi `f < 5` ở `bh3_unity_step_frame()`; nới periodic flush `runtime.log` từ `2s` → `10s` (giữ flush tức thì cho `ERR`/`FATAL`/`CRASH`/`OOM` và `crash.log` raw `FsWriteOption_Flush`).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, link `-ldeko3d` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,074,342 B` / `1.98 MB`, `2027-01-01 10:14:34`).

### Real Nintendo Switch Hardware Test #8 Analysis & 5-Part Fix Pass (2027-01-01)
- **Số liệu thực tế từ Test #8 (`switch/Honkai-Impact-3rd-nx/logs/{runtime,server70}.log`, `perf.csv`):**
  - `indexed 8123 DKPKv4 shaders in 404 ms (in-RAM=30.31 MB)`, **`pools=1`** (`VRAM=55–117/160 MB`), `clocks`: **`FastLoad` OK** → `1785/460/1331 MHz` khi boot/load & **`1581/460/1331 MHz`** khi chơi ổn định.
  - **Title/Menu đạt `60.0 FPS`**, không còn yo-yo overflow pool hay flush `hot_shaders.dkcache`.
- **5 nguyên nhân gốc rễ phát hiện từ log + ảnh 1–5:**
  1. **Boot vẫn chậm (`54.6s`):** Disassembly `libunity.so @ 0x11817f8` cho thấy Unity **luôn** gọi `CopyDirectory("assets/bin/Data/Managed", ".../files/il2cpp", overwrite=1)` (`bl 0x1b496d0`) mỗi lần mở → giải nén lại `65.4 MB` (`10.9s -> 30.5s` = **`19.6s` phí mỗi lần boot**).
  2. **Load màn vẫn chậm (`62.7s` Stage 1 / `58.1s` Stage 2):** `libunity.so` import `fopen`/`fseek`/`fseeko`/`fread` (không dùng `pread`); `setvbuf(128 KB)` trên mode `"r"`/`"rb"` làm newlib **vứt bỏ toàn bộ buffer 128 KB sau mỗi `fseek()`** (32x read amplification khi đọc AssetBundle).
  3. **Ảnh 4 & 5 lỗi hình nghiêm trọng khi chuyển sang Stage 2:**
     - **Sọc đa giác khổng lồ:** `[dkgles3] MISS shader 97535a1fac5cc01e (vs)` + `f032f7530a71eabf (fs)` tại `625026 ms` (khi vào Stage 2, `miss_sh=0 -> 4`); `fallback_vs` không biến đổi đỉnh nên vẽ tam giác thô căng khắp màn hình. (Chưa có 2 file `.glsl` đó trong `logs/shaders/` gửi kèm.)
     - **Nhiễu lốm đốm trên Keqing (`1024×1024` ETC2):** Xác nhận lỗi nhiễu `1024×1024` ETC2 xảy ra **ngay cả trên phần cứng Tegra X1 thật** khi tắt `large_etc2` SW decode.
  4. **Thiết lập Video mặc định (Ảnh 1–3):** Cần seed sẵn cấu hình `Custom` (`Rendering Accuracy=Mid`, `Shadow=Mid`, `FPS in combat=60`, `FPS out of combat=60`, `Reflection=Low`, `Physics=ON`, `Post Processing=ON` + `High Quality` + `HDR` + `AA` + `Distortion`, `GI=Low`, `AO=Low`, `Volumetric Light=Mid`, `Setting Details=Mid`, `Battery Saver=Off`).
  5. **Ẩn icon nút di chuyển ảo (Joystick) khi vào trận** mà vẫn giữ nguyên điều khiển cần gạt trái Switch (`id=10`).
- **5 bản sửa đã build vào [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (100% native `deko3d`):**
  1. **`source/so_util.c`:** Patch có 3 guard `libunity.so+0x11817f8` (`bl CopyDirectory` → `mov w0, #1`) khi 3 file cache (`global-metadata.dat >= 60 MB`, `mscorlib.dll-resources.dat`, `etc/mono/config`) đã tồn tại trên SD → cắt ngay **`~19.6s`** mỗi lần boot.
  2. **`source/libc_shim.c`:** Chỉ dùng `setvbuf(128 KB)` cho mode ghi `"w"`; mở rộng cache hợp nhất **`64 × 256 KB` (`16 MB` lazy heap)**; thêm bảng `HfRoFile[64]` (`_IONBF`) route `hf_fread`/`hf_fseek`/`hf_fseeko`/`hf_ftell`/`hf_ftello`/`hf_feof`/`hf_ferror`/`hf_clearerr`/`hf_getc`/`hf_fgetc` qua `pcache_read_locked()` (**0 syscall** cho `fseek`/`ftell`/cache hit, dứt điểm 32x read amplification).
  3. **`source/dkgles3/{dk_draw.c,dk_resources.c,dk_internal.h,dk_etc2.c}`:** Skip draw khi `p->vs == g_dk.fallback_vs` (chống sọc tam giác khổng lồ); khôi phục `large_etc2` SW decode cho `>=1024px` (giữ `mip_drop > 1024` sắc nét); tăng `DK_IMAGE_POOL_SIZE` `160 MB → 224 MB` (giữ `pools=1` ổn định qua Stage 1–2); tối ưu `mb_etc2_decode_gl()` ghi `uint32_t` theo row-pointer fast path.
  4. **`source/bh3_unity_boot.c`:** Seed mặc định `GENERAL_DATA_V2_PersonalGraphicsSettingV2`, `GENERAL_DATA_V2_GraphicsGrade=6`, `GENERAL_DATA_V2_IsConvertedFromPersonalGraphicsSetting=1` (chỉ khi key chưa tồn tại trong `playerprefs.tsv`); log đầy đủ `%.512s` khi key chứa `PersonalGraphics`.
  5. **`source/dkgles3/{dk_internal.h,dk_shaders.c,dk_draw.c}`, `source/hf_imports.c`, `source/bh3_unity_boot.c`:** Theo dõi cờ `g_bh3_in_combat_hud` (`InLevelMainPageContext:StartUp`/`MonoInLevelUICanvas:Start` → `1`; pause/main/result/`PlayerSpeedTimeCurrentKeyName` khác `InLevel` → `0`); cache UBO offset `hlslcc_mtx4x4unity_ObjectToWorld`, `hlslcc_mtx4x4unity_MatrixVP` & attrib `in_POSITION0` lúc link; lọc riêng các quad UI góc dưới trái (`px∈[-16,304], py_bot∈[-16,295]`, kích thước `<=310×310`) bằng staging copy index zeroed (trước `prepare_draw()`, không ảnh hưởng menu/settings/HP/skill hay input cần trái Switch).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,082,534 B` / `1.99 MB`, `2027-01-01 10:44:51`).

### Raw `GLSLPROGRAM` Shader Extraction Fix (`CriMana/AndroidH264Rgb` & Full Pack Rebuild, 2027-01-01)
- **Nguyên nhân gốc rễ 2 shader bị miss ở Stage 2 (`sh_97535a1fac5cc01e_vs.glsl` len `3,897 B`, `sh_f032f7530a71eabf_fs.glsl` len `4,323 B`):**
  - Hai shader này là **subprogram #1** của `CriMana/AndroidH264Rgb` nằm ngay trong `base.apk` (`assets/bin/Data/01205c74879764ae9b7e3fe90473f53f`).
  - Khác với `8,130` shader HLSL/CGPROGRAM (đặt `#ifdef VERTEX\n` trước rồi mới `#version 300 es`), các shader viết tay kiểu **raw `GLSLPROGRAM`** (`CriMana/AndroidH264Rgb` = `24` subprograms, `CriMana/AndroidH264DummySupportCheck` = `3` subprograms) đặt `#version 300 es` + `#extension` + `GLSL_SUPPORT_INCLUDED` **trước** `#ifdef VERTEX\n`. Vì `split_gles3_blob()` trước đó chỉ tìm `#ifdef VERTEX\n` có `<u32 slen>` ngay phía trước và kiểm tra `#version` trong `vs[:64]`, cả `27` subprogram (`54` VS/FS) này đều bị bỏ sót.
  - Đã kiểm tra chéo: `files/Data/data/*.unity3d` (`421` file: `412` bảng mã hóa + `9` UnityFS) có **`0` Shader**; `11` shader không biên dịch trong `.tmp/extracted_shaders` là `4` VR multiview (`GL_OVR_multiview2`) + `7` geometry shader (`GL_OES_geometry_shader`) không dùng trên Switch.
- **Các bản vá đã thực hiện:**
  - [extract_all_bh3_shaders.py](file:///e:/!port/Honkai%20Impact%203rd/tools/extract_all_bh3_shaders.py): tự trỏ `WMV_DIR` sang `files/StreamingAsb/android` khi `*.wmv` đã chuyển chỗ; bổ sung Pass 2 đọc bảng subprogram Unity `2017.4` cho raw `GLSLPROGRAM` (tách preamble `#version ... GLSL_SUPPORT_INCLUDED` ghép vào cả VS và FS, và **không** chèn thêm `precision highp float;` vào FS có `GLSL_SUPPORT_INCLUDED` để khớp byte-for-byte runtime Unity).
  - [build_bh3_dksh_pack.py](file:///e:/!port/Honkai%20Impact%203rd/tools/build_bh3_dksh_pack.py): dedup tên sampler theo `sampler_name_to_bind` (tránh lặp binding/metadata với nhánh `#if ... samplerExternalOES _TextureRGB; #else sampler2D _TextureRGB; #endif`), quét thêm `sh_*.glsl` đặt trực tiếp ở `logs/`, và tự giữ lại các file `.v4bin` đã biên dịch sẵn trong `.tmp/dksh_cache/` (giữ nguyên `2` libunity internal blit shaders `0x0d31ea193e156c37` & `0x496ed799f7256ed1` dù `logs/shaders/` trống).
- **Kết quả trích xuất & đóng gói:**
  - `extract_all_bh3_shaders.py`: `base.apk` (`1,298` file, `115` Shader, `0` lỗi) + `333/333` `.wmv` (`206,579` subs, `0` lỗi, `3,164` Shader) → **`8,184`** shader duy nhất (`VS=2,016`, `FS=6,168`, **+54** raw `GLSLPROGRAM`).
  - `build_bh3_dksh_pack.py`: **`OK=8,175`** (`FAIL=11` cũ — `0` lỗi mới trên 54 shader mới) → [shaders.dkpack](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/shaders.dkpack) (**`31,851,016 B` / `30.38 MB`**, **`8,177` entries**, `DKPK v4`).
  - Verify index `shaders.dkpack`: **PASS** `0xbee66f30eb35c467` (VS `97535a1fac5cc01e`), `0xe45c89d376e6f4c8` (FS `f032f7530a71eabf`), `0x0d31ea193e156c37` (blit VS), `0x496ed799f7256ed1` (blit FS), fallbacks `0`/`1`.

### Real Nintendo Switch Hardware Test #9 Analysis & 4-Part Fix Pass (2027-01-01)
- **Số liệu thực tế từ Test #9 (`switch/Honkai-Impact-3rd-nx/logs/{runtime,server70}.log`, `perf.csv`, 6 ảnh chụp màn hình):**
  - **Boot giảm mạnh:** `54.6s -> 39.4s` (`-15.2s`), xác nhận patch skip `il2cpp CopyDirectory @ 0x11817f8 (3/3 guards OK)`.
  - **Shader hoàn chỉnh:** **`miss_sh=0`** suốt cả 3 màn (`shader_miss.log=0 B`, `6,960+` frames, `0` crash).
  - **Vấn đề còn tồn tại:**
    1. **Load màn vẫn ~58–62s:** Stage 1 (`fr 1533`) `61,762.6 ms`, Stage 2 (`fr 2925`) `58,156.0 ms`, Stage 3 (`fr 6083`) `57,638.3 ms`.
    2. **Spike & tụt FPS trong combat:** Spike `7,806.9 ms` (`fr 4315`, khi `img_pool[1..4]` liên tục mở rộng `224->352 MB / pools=5`); FPS tụt `27.5 -> 20 FPS` lúc `402.9s` (`~490` draws) khi CPU tự hạ `1785 -> 1581 MHz`; yo-yo `reclaimed pool[4]` (`523.3s`) rồi `expanded pool[4]` (`524.8s`).
    3. **Lỗi texture nền/bầu trời/tường (Ảnh 4–6):** Keqing (`1024×1024` SW-decoded) đã sạch hoàn toàn, nhưng texture môi trường/skybox/tường **`64..512px`** (đi đường HW ETC2) bị sọc nhiễu nặng — khẳng định silicon Tegra X1 GM20B không có bộ giải mã phần cứng ETC2 tin cậy trên mọi kích thước.
    4. **Nút di chuyển ảo vẫn hiện:** Unity gọi `__android_log_write` (`bh3_missing_imports.c`), **không** gọi `hf_android_log_print` (`hf_imports.c`), nên `g_bh3_in_combat_hud` chưa bao giờ bật `1`; thêm lỗi chuỗi con `"MainPageContext"` khớp nhầm `"InLevelMainPageContext"`.
    5. **Tất cả thread chạy dồn trên Core 0:** `hf_pthread_create()` & `bh3_server70_thread()` chưa gọi `svcSetThreadCoreMask`, khiến 15+ thread Unity/IL2CPP/AssetBundle/Wwise/Python cạnh tranh chung 1 nhân CPU với Main/Render.
- **4 nhóm bản vá đã build vào [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (100% native `deko3d`):**
  1. **SW-decode TOÀN BỘ ETC1/ETC2/EAC + đường nhanh `BGR565_Unorm` (`2 BPP`):**
     - [dk_etc2.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_etc2.c): hỗ trợ thêm `GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2` (`0x9276`/`0x9277`), thêm `mb_etc2_decode_rgb565_gl()` xuất trực tiếp `RGB565` (`DkImageFormat_BGR565_Unorm`, giảm **50% VRAM & staging DMA**).
     - [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c): bỏ giới hạn kích thước `small_etc2`/`large_etc2` trong `should_sw_decode_etc2()`; map `ETC1`/`RGB8_ETC2` → `BGR565_Unorm`, `RGBA8_ETC2_EAC`/`PTA1` → `RGBA8_Unorm`, các định dạng sRGB → `RGBA8_Unorm_sRGB`; bật mip cap `>1024px` cho cả `sw_etc2` và guard `total <= DK_STAGING_SIZE`.
  2. **Ẩn thực sự nút di chuyển ảo trong trận:**
     - [bh3_missing_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_missing_imports.c) & [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c): gắn `bh3_track_combat_hud_msg()` vào `bh3_android_log_vprint`/`bh3_android_log_write`, sửa lỗi substring (`strstr("MainPageContext") && !strstr("InLevel")`), bắt thêm `InLevelMainPageContext:SetupView` & `WorldMapPageContext`, log `[hud] in_combat_hud=0/1`.
     - [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c): cho phép FBO UI `1280×720` & `depth_test && !depth_write` trong `filter_combat_joystick_quads()`, thêm log `[hud/joy]` (8 batch đầu) xác nhận tọa độ ẩn thực tế.
  3. **Phân bổ 3 nhân CPU, nâng xung & chống yo-yo VRAM:**
     - [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c): `hf_thread_trampoline()` gọi `svcSetThreadCoreMask(handle, 1 + (seq & 1), 0x7u)` phân bổ worker threads xen kẽ **Core 1 & Core 2** (chừa **Core 0** cho Main/GL); [bh3_server70.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_server70.c) ghim `server70` sang **Core 2**.
     - [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c): mở rộng `HF_MAX_RO_FILES` `64 -> 128`, `HF_PCACHE_MAX_READ` `128 KB -> 256 KB`, attach `HfRoFile` cho mọi mode chỉ đọc (giữ `64×256 KB = 16 MB` slab để an toàn RAM).
     - [nx_clocks.c](file:///e:/!port/Honkai%20Impact%203rd/source/nx_clocks.c): nâng `NX_SAFE_CPU_HZ` → **`1785 MHz`** (Boost chính thức của HOS, giữ GPU handheld `460.8 MHz` & RAM stock `1331 MHz`).
     - [dk_core.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_core.c): thêm hysteresis `>=64 MB` slack trước khi `dkgles_trim_empty_pools(1)`.
  4. **Bộ đo chi tiết `[spike]` cho mọi frame `>=500 ms`:**
     - [libc_shim.h](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.h), [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c), [dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_api.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_api.h), [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c), [dk_core.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_core.c), [hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c): ghi rõ `io_ms (sd_mb, hit/miss, open, stat, ro_attach/bypass)`, `etc2_ms`, `tex_ms`, `draw_ms` khi có spike/load màn.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, link `-ldeko3d` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,090,726 B` / `1.99 MB`, `2027-01-01 11:25:23`).

### Real Nintendo Switch Hardware Test #10 `[spike]` Analysis & 3-Layer I/O + Texture + Joystick Fix Pass (2027-01-01)
- **Số liệu `[spike]` thực tế từ Test #10 (`switch/Honkai-Impact-3rd-nx/logs/{runtime,server70}.log`, `perf.csv`, 5 ảnh):**
  - **Stage 1 load (`fr 2982`):** `total=68,011.0 ms` → **`io=56,665.4 ms` (`83.3%`!)** với **`sd=1,770.0 MB`, `hit=90,032`, `miss=7,144`, `open=6,293`, `stat=12,497`**, trong khi `etc2=2,306.2 ms` (`3.4%`), `tex=2,424.1 ms`, `draw=6.2 ms`.
  - **Stage 2 load (`fr 3986`):** `total=64,293.4 ms` → **`io=54,429.5 ms` (`84.7%`!)** với **`sd=1,655.0 MB`, `open=6,104`, `stat=12,316`**, `etc2=2,143.1 ms` (`3.3%`).
  - **Loading settings (`fr 383–384`):** `total=31,168.6 ms` → **`io=29,201.7 ms` (`93.7%`!)** với **`stat=12,844`** (`sd=72.9 MB`).
  - **Multi-core & FPS xác nhận hoạt động tốt:** `tid #0..#11` phân bổ đều Core 1/2; combat trung bình **`30.0 FPS`** (`clk=1785/460/1331 MHz`, Peak RAM `2,954/3,189 MB`); `[hud] in_combat_hud=1` và `[hud/joy]` ẩn thành công khi đứng yên (`hid 91/448 quads`).
  - **3 lỗi còn lại tìm đúng gốc rễ:**
    1. **I/O thrashing (`83–94%` thời gian load):** `pcache` cũ đánh khóa theo `fd` và bị `fclose` xóa sạch (`evicted 63 stale slot(s)`), cộng `6,293` lần `open()/close()` lặp lại trên cùng `.wmv` và `12,497` lần `stat()` không cache dương.
    2. **Lỗi texture (`drop=2`, Kiana/Hyperion Bridge đen, `MISS shader 8921503549179fa4`):**
       - `BGR565_Unorm` thiếu `swz[3] = DkImageSwizzle_One` nên shader đọc alpha ngẫu nhiên/0.
       - Texture `sw_etc2` đơn mip `2048×2048` (`8–16 MB`) vượt `DK_STAGING_SIZE` bị drop (`drop=2`).
       - Xuất hiện 1 shader blit nội bộ Unity `sh_8921503549179fa4_fs.glsl` (`410 B`).
       - Đã verify bit-for-bit `dk_etc2.c` khớp 100% (`0/3,000` block lỗi) với `texture2ddecoder`.
    3. **Nút di chuyển ảo hiện lại khi gạt cần trái:** `android_ndk_shim.c` đặt anchor ở `(232, 534)` bán kính `105` nên khi đẩy cần lên/phải, vòng joystick trượt vượt `py=295 / px=304` của `filter_combat_joystick_quads()`.
- **4 nhóm bản vá đã build:**
  1. **Bộ tăng tốc I/O 3 tầng (giữ nguyên RAM `16 MB`, [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):**
     - **Layer A — Positive `stat()`/`access()` cache (`g_pos_stat_ht[4096]`):** FNV-1a + djb2 double-hash, trả kết quả `0` syscall; xóa sạch trong `neg_stat_invalidate_all()` và khi đóng FD ghi.
     - **Layer B — Path-hash-keyed `pcache` (`256 × 64 KB = 16 MB`):** sống sót qua `open()`/`close()` chỉ đọc; chỉ invalidate khi ghi/xóa/đổi tên.
     - **Layer C — Pool 32 FD chỉ đọc bền vững (`HF_VFD_BASE = 0x80000`, `128` virtual handles):** cache handle mở sẵn cho `.wmv`/`.unity3d`/`.pck`/`.usm`/`.dat`, trả `0` syscall cho `open`/`close`/`lseek`/`fstat` khi trúng pool.
  2. **Sửa texture ([dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c)):**
     - Set `swz[3] = DkImageSwizzle_One` cho mọi `DkImageFormat_BGR565_Unorm`.
     - Strip-decode & upload (`<=2 MB`/strip) cho texture `sw_etc2` lớn (`2048×2048` → `drop=0`).
     - Log `[dkgles3/COMP-HW]` (24 texture đầu) để xác định `12` texture nén còn lại nếu còn lỗi trên Sirin.
  3. **Giữ ẩn joystick ảo khi đang di chuyển ([android_ndk_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/android_ndk_shim.c), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):** dời anchor cần trái về `(155, 565)` bán kính `72` và nới biên lọc `px∈[-20,315], py∈[-20,380], <=360×360`.
  4. **Bổ sung shader blit `sh_8921503549179fa4_fs.glsl` (`canon=0x81de70b561dc27c6`):** rebuild [shaders.dkpack](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/shaders.dkpack) (**`31,851,584 B` / `30.38 MB`**, **`8,178` entries**, `FAIL=11` cũ).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, link `-ldeko3d` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,098,918 B` / `2.00 MB`, `2027-01-01 12:34:33`).

### Real Nintendo Switch Hardware Test #11 Analysis & 5-Part Rendering/Input/IO Fix Pass (2027-01-01)
- **Số liệu thực tế từ Test #11 (`switch/Honkai-Impact-3rd-nx/logs/runtime.log`, `perf.csv`, 9 ảnh chụp màn hình):**
  - **I/O 3 tầng giảm tải rõ rệt:**
    - **Loading Settings:** `31.2s -> 12.9s` (**2.4x** nhanh hơn)
    - **Stage 1 Load:** `68.0s -> 31.6s` (**2.2x** nhanh hơn; `sd` `1,770 MB -> 314 MB`, `stat` `12,497 -> 373`)
    - **Stage 2 Load:** `64.3s -> 27.5s` (**2.3x** nhanh hơn; `sd` `1,655 MB -> 214 MB`, `stat` `12,316 -> 360`)
  - **Shader & Texture upload sạch:** **`miss_sh=0`** (`shader_miss.log = 0 B`), **`drop=0`** (`2048×2048` strip upload OK), chỉ còn `12` texture `ASTC_6x6` (`0x93b4`, `dk=88`) đi đường HW.
  - **Nguyên nhân gốc rễ các lỗi còn lại:**
    1. **Lỗi hình học / kéo giãn polygon khổng lồ & sọc tường (Ảnh 1–9):** Giống hệt giữa HW ETC2 (Test #9) và SW ETC2 bit-exact (Test #11) nên **không phải** lỗi giải mã ETC2 mà là lỗi vertex/shader/UBO trong `dkgles3`:
       - **Maxwell không hỗ trợ native vertex attribute `3x16` / `3x8`** (`GL_HALF_FLOAT`/`SHORT`/`BYTE` 3-component).
       - **18 sampler dùng chung tên giữa VS và FS** (trên `390` VS shaders có sampler như `_AnimPosMap`, `_DisplacementMap`, `_VertexOffsetTex`, `_NoiseTex`, `_MainTex`) chưa được đồng bộ `unit` từ FS sang VS khi game gọi `glUniform1i`.
       - **175 shader `UnityInstancing_PerDraw0`** bị `size = 0` trong `DKPK v4` do `parse_std140_block()` bỏ qua `struct unity_Builtins0Array_Type`.
       - **`glUniformMatrix{3,4}fv` / `glProgramUniformMatrix{2,3,4}fv`** bỏ qua cờ `transpose != GL_FALSE`.
    2. **Joy-Con phải không xoay camera & nút di chuyển ảo vẫn chớp nháy khi di chuyển:** Vòng lặp input thực tế của Unity nằm ở **`bh3_poll_input()` trong [main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c)** (không phải `android_ndk_shim.c`), chưa đọc `padGetStickPos(pad, 1)` (cần phải) và vẫn tiêm cần trái kiểu 1-pha tại `(185±95, 565±95)`. Ngoài ra `filter_combat_joystick_quads()` chưa khóa chặt phép chiếu orthographic 2D.
    3. **Vẫn còn `open=7,492` (~15s khi load màn):** `HF_VFD_POOL_SZ=32` bị đầy do Unity giữ đồng thời `>32` file `.wmv` mở cùng lúc (`fd=205/206`).
- **5 nhóm bản vá đã build (100% native `deko3d`, không cần đổi `shaders.dkpack`):**
  1. **Đồng bộ sampler VS+FS, khôi phục `UnityInstancing_PerDraw0` & sửa matrix transpose ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_shaders.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_shaders.c)):**
     - Thêm `fs_to_vs_samp[DK_MAX_SAMPLERS_PER_SH]` và truyền `unit` sang `vs_sampler_units[]` mỗi khi `glUniform1i` cập nhật sampler FS.
     - Gọi `restore_world_icon_instancing_layout(e)` trong `parse_v4_payload_locked()`, mở rộng nhánh tổng quát khôi phục layout `2` instance (`256 B`, `ObjectToWorldArray` + `WorldToObjectArray`) cho mọi shader `UnityInstancing_PerDraw0` có `size == 0` mà giữ nguyên các UBO member khác; thêm log một lần `[dkgles3/UBO-Q]`.
     - Thêm `write_prog_mat_data()` thực hiện transpose thật cho `glUniformMatrix{3,4}fv` và `glProgramUniformMatrix{2,3,4}fv` khi `transpose != GL_FALSE`.
  2. **Giả lập vertex attribute `3x16`/`3x8` → `3x32 Float` + siết lọc HUD + diagnostics ([dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c), [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c)):**
     - Thêm cache LRU `64` slot `DkVtx3xCacheEntry` (`data_pools` cho VBO tĩnh, staging cho VBO động/client) giải nén `GL_HALF_FLOAT`/`SHORT`/`UNSIGNED_SHORT`/`BYTE`/`UNSIGNED_BYTE` 3-component sang `DkVtxAttribSize_3x32` `Float` (`stride=12`), kèm `dkgles_vtx3x_invalidate_buf()` gọi khi xóa/sửa buffer.
     - Thêm log một lần `[dkgles3/VTX-FMT]` (tối đa 24 format duy nhất), `[dkgles3/VTX-3X]` (16), `[dkgles3/INST]` (8).
     - Siết `filter_combat_joystick_quads()` chỉ áp dụng cho phép chiếu 2D orthographic (`|VP[3]|,|VP[7]|,|VP[11]| <= 0.01`, `|VP[15]-1| <= 0.05`) và nới biên ngang `px<=335`.
  3. **Xoay camera bằng Joy-Con phải + neo cần trái 2-pha ([main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c)):**
     - Cần trái (`id=10`): 2-pha anchored tại `(155, 565)`, bán kính `70` (frame đầu chạm tâm `(155,565)`, các frame sau kéo quanh tâm → joystick luôn nằm gọn trong vùng ẩn).
     - Cần phải (`id=16`): kéo cảm ứng 2-pha mượt (deadzone `0.16`, soft rescale) trong vùng giữa màn hình (`(640, 320)`, biên `[400..880] × [140..480]`), tự nhả 1 frame để recenter xoay vô hạn 360°.
  4. **Mở rộng pool VFD chỉ đọc ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):** tăng `HF_MAX_RO_FILES` `128 -> 192`, `HF_VFD_MAX_OPEN` `128 -> 256`, `HF_VFD_POOL_SZ` `32 -> 128` để giữ toàn bộ `.wmv` đang mở trong pool.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới ở 5 file sửa, link `-ldeko3d` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,107,110 B` / `2.01 MB`, `2027-01-01 12:59:07`).

### Real Nintendo Switch Hardware Test #12 Analysis & Build #13 (Shader Normalization, `render_diag.log`, VFD Decoupling) (2027-01-01)
- **Kết quả thực tế từ Test #12 (`switch/Honkai-Impact-3rd-nx/logs/`, 9 ảnh chụp màn hình):**
  - **ĐÃ FIX & XÁC NHẬN:** Joystick ảo ẩn sạch 100% (không còn chớp nháy khi di chuyển), xoay camera bằng Joy-Con phải hoạt động mượt 360°, combat giữ `30.0 FPS`, `0` crash, `drop=0`, `fmtm=0`, `fb_tex=0`, `RAM=3,015/3,189 MB`.
  - **Đã loại trừ bằng số liệu Test #12:** `VTX-3X=0`, `UBO-Q=0`, `INST=0`, `ASTC-GUARD=0`, `mipdrop=0`. Toàn bộ lỗi bề mặt (váy Sirin nhiễu tím/trắng, tàu Sapphire sọc khối xanh/tím/trắng, tường Stage 1 & tòa nhà Stage 2 moiré) giống hệt qua Test #9–#12 → **không phải** do `dk_etc2.c`, `BGR565`, `strip_upload`, `VTX-3X`, `fs_to_vs_samp`, hay `UnityInstancing`.
  - **Xác minh 100% nguyên nhân 3 shader bị dump lại (`6cac93a8f7a5463e`, `77dad5d028c3fb8a`, `d09d09f674a23757`):** Unity tự chèn dòng `#define UNITY_RUNTIME_INSTANCING_ARRAY_SIZE 32\n` ở runtime làm đổi hash FNV-1a; khi bỏ dòng đó ra, cả 3 khớp chính xác hash đã có sẵn trong `shaders.dkpack` (`bea4eef591dc5514`, `11fd8c276595d9c4`, `698ed39aae2ec3bd`). Đồng thời `dump_missing_shader()` trước đây chưa ghi vào `logs/shader_miss.log` nên file luôn `0 B`.
  - **Kiểm tra offline `libdeko3d.a` & `build_bh3_dksh_pack.py`:** `varying_loc` `0` collision trên toàn bộ `8,184` shader; `bad_uni=0`, `bad_io=0`, `iface_blk=0`; `dkCmdBufCopyBufferToImage` tính `rowLength` đúng theo byte; `pickTileSize` chỉ có mismatch `(6,7,8)` đã workaround sẵn.
  - **Nguyên nhân `VTX-FMT` không ghi được Stage 1 & `open=7,463`:** `VTX-FMT` cap `24` đầy ngay ở main menu (`91.5s`, trước Stage 1 tại `147.9s`). `vfd_open_readonly()` mở file trên SD rồi mới phát hiện hết slot `refcnt==0` nên đóng và trả `-2`, khiến `hf_open()` mở file **lần thứ 2** trên SD (`fd=200..203`).
- **4 nhóm bản vá đã build trong Build #13 (100% native `deko3d`, không cần đổi `shaders.dkpack`):**
  1. **Sửa triệt để miss shader instancing + ghi `shader_miss.log` ([dk_shaders.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_shaders.c)):**
     - `dk_glShaderSource()` tự động bỏ dòng `#define UNITY_RUNTIME_INSTANCING_ARRAY_SIZE <digits>\r?\n` (trong 512 byte đầu) trước khi tra hash (cả bản nguyên và bản trim newline, rồi kết hợp chuẩn hóa `#version 300/310->320` + `UNITY_SUPPORTS_UNIFORM_LOCATION 0->1`).
     - `dump_missing_shader()` ghi thêm 1 dòng tóm tắt vào `logs/shader_miss.log`; đã dọn 3 file `.glsl` cũ trong `logs/`.
  2. **Đại tu cơ chế log chẩn đoán render/texture ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c), [dk_core.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_core.c)):**
     - Tách riêng `VTX-FMT` menu (`32` slot) và `VTX-COMBAT` (`64` slot, kèm tên attribute & `vs_hash`) + cảnh báo `[dkgles3/VTX-ALIGN]`.
     - Thêm chụp snapshot 1 frame chiến đấu (`dkgles_diag_begin_frame`/`dkgles_diag_end_frame`, tối đa 4 snapshot/phiên, **0 overhead** ở frame thường) ghi ra **`logs/render_diag.log`**: bảng tổng hợp định dạng toàn bộ texture sống, danh sách tới `80` texture đặc biệt (ASTC/Cube/3D/Array/NPOT/partial mip/swizzle/skip_srgb), và tới `450` draw call của frame đó `(fbo, prog, vs, fs, vtx[], tex[])` kèm cờ `[ANOMALY: MIP_UNUPLOADED | MIP_ON_LV1 | VTX_UNALIGN | ASTC_NONMULT | FBO_FEEDBACK | SWZ_OVR | LARGE_DYN_VBO]`.
  3. **Sửa cắt chữ số trái nhất của thanh HP ([dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):** thu hẹp biên phải `filter_combat_joystick_quads()` `px > 335.0f -> px > 280.0f`.
  4. **Tách metadata cache VFD khỏi OS fd trực tiếp ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):** nâng `HF_VFD_POOL_SZ=512`, `HF_VFD_MAX_OPEN=512`, giới hạn `HF_VFD_MAX_OS_FDS=96` (LRU close + mở lại lười `vfd_ensure_os_fd_locked()` khi `pcache` miss hoặc `mmap`, **0 mở lại SD** trên cache hit, **0 double-open** khi hết slot), thêm `flags=0x%x` vào log `[io/HI-FD]`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, link `-ldeko3d` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,123,494 B` / `2.03 MB`, `2027-01-01 13:37:48`). Backups `backup1.zip` (`3,698,739 B`) & `backup2.zip` (`3,720,744 B`) nguyên vẹn.

### Real Nintendo Switch Hardware Test #13 Analysis & Build #14 (Stat Pre-warm, 256 KB pcache, 3-Core ETC2, 1-Shot Ground-Truth Texture/Vertex Probe) (2027-01-01)
- **Kết quả thực tế từ Test #13 (`switch/Honkai-Impact-3rd-nx/logs/`, 10 ảnh chụp màn hình):**
  - **ĐÃ FIX & XÁC NHẬN:**
    - `miss_sh=0`, `shader_miss.log = 0 B` (0 `.glsl` dump mới).
    - Số đầu tiên thanh HP hết bị cắt (`4442 / 4442`, `4819 / 4819`), joystick ảo vẫn ẩn sạch 100%.
    - VFD decoupling giảm `open` Stage 2 từ `7,463 -> 409` (**-94.5%**), `io` từ `13.8s -> 8.20s`.
    - Đã thu đủ 4 snapshot `logs/render_diag.log` (`1,202` dòng).
  - **Đã loại trừ dứt điểm cho lỗi texture:** `dk_etc2.c` (verify host `0/65,536` mismatch trên cả `0x9274` & `0x9278`), `shaders.dkpack` / `transpile_ue4_glsl` (khớp varying/UBO/sampler), `HALF_FLOAT` riêng lẻ, `DYN>512K` riêng lẻ, `ETC2-STRIP` riêng lẻ, ASTC/mipmaps/drop/compaction.
  - **Nguyên nhân các đợt khựng & load lâu:**
    - Boot `stat()` storm: `fr=374` (`stat=2,074`, `io=7.32s`) + `fr=375` (`stat=928`, `0.0 MB` đọc, `io=2.20s`) ≈ **`~5s`**!
    - Khựng ngay sau thang máy mở ra buồng lái: `fr=928` (`1.55s`) + `fr=929` (`3.97s`) = **`5.52s`** (`80.6 MB` đọc ở block `64 KB`, `184` open, `261` stat).
    - Stage 1 (`21.94s`): `io=10.71s` (`314 MB` / `64 KB`), `etc2=2.31s` (1 nhân). Stage 2 (`17.43s`): `io=8.20s` (`214 MB` / `64 KB`), `etc2=2.15s` (1 nhân).
    - 3 spike nhân tạo `360–533 ms` do ghi `render_diag.log` không buffer.
- **4 nhóm bản vá đã build trong Build #14 (100% native `deko3d`, không cần đổi `shaders.dkpack`):**
  1. **Tối ưu I/O & stat cache ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):**
     - Nâng `HF_POS_STAT_SLOTS` `4096 -> 8192` + `HF_NEG_STAT_SLOTS` `2048 -> 4096` với 4-slot linear probing và cờ `pinned` (`neg_stat_invalidate_all()` chỉ xóa entry không pin để không mất cache asset khi ghi `PlayerPrefs`/log).
     - Thêm `bh3_prewarm_stat_cache_once()` dùng `libnx` `fsFsOpenDirectory` + `fsDirRead` (batch `64` entry) nạp sẵn `files/StreamingAsb/android`, `files/Data/data`, `files/Audio/GeneratedSoundBanks/Android`, `resources` (kèm negative lookup tức thì cho file không tồn tại trong thư mục đã quét).
     - Đổi `pcache` từ `256 × 64 KB` → **`64 × 256 KB`** (`16 MB`, **0 MB RAM tăng thêm**), `HF_PCACHE_MAX_READ` `256 KB -> 512 KB`, giảm 4× số Horizon FS IPC read calls.
     - Thêm `.imy` vào `is_poolable_asset_path()` cho các lệnh mở `stdlib-common.imy` của Python lúc boot.
  2. **Giải mã ETC2 song song 3 nhân ([dk_etc2.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_etc2.c)):**
     - Thay `memcpy` từng pixel bằng pack `uint32_t` trực tiếp.
     - Thêm thread pool bền vững 2 worker (`CondVar`, chunk `8` block-rows) chạy song song với GL thread (tổng 3 nhân) cho texture `>= 64×64`.
  3. **Tắt spike `render_diag.log` & thêm probe 1-shot chính xác ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - Vô hiệu hóa tự chụp `render_diag.log` (loại bỏ các spike `360–533 ms`).
     - Ghi metadata upload (`probe_up_*`, `probe_swz_gl`, `probe_raw_head/mid`, `probe_dec_head`) và chụp **1 lần duy nhất** 4 draw mục tiêu (`wall`, `sirin_body`, `sirin_hair`, `clean_ctrl`) ra **`logs/tex_probe.txt`** kèm readback VRAM mip 0 thành **`logs/probe_<tag>_b<binding>_t<tid>.ppm`** (`<= 256×256`), so sánh trực tiếp byte trước GPU (`dec_head`) vs sau GPU (`gpu_head`), cùng 6 vertex giải mã + index + uniform `_MainTex_ST`/`_Color`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, link `-ldeko3d` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,139,878 B` / `2.04 MB`, `2027-01-01 14:07:44`). Đã dọn file test host `.tmp/test_etc2.*`.

### Build #14b Hotfix — Fix `Updating settings... 0.00%` Hang (`source/libc_shim.c`) (2027-01-01)
- **Nguyên nhân gốc rễ (từ Test #14 `runtime.log` & `server70.log`):**
  - Pre-warmer stat cache trong Build #14 khiến game coi file local `files/Data/data/1941667285_A1D3EDCBA0267481D156E19BCA59D6FFBD424E6A.unity3d` không hợp lệ và cố tải lại từ `127.0.0.1:8081` (`404`), đứng ở `Updating settings... 0.00 %`:
    1. `path_is_direct_child_of_prewarmed(m)` trả thẳng `ENOENT` mà không fallback xuống `stat()` thật khi cache miss.
    2. `bh3_prewarm_stat_cache_once()` gán `st_mode = S_IFREG | 0444` (read-only) và `st_mtime = 0`.
    3. `pos_stat_lookup()` dừng sớm khi gặp slot `h1 == 0` dù `neg_stat_invalidate_all()` xóa các slot unpinned giữa chuỗi probe; `pos_stat_insert_ex_locked()` có thể ghi đè entry `pinned`.
    4. `bh3_prewarm_stat_cache_once()` dừng sớm khi `got < 64` và không bỏ qua entry `file_size <= 0`.
- **Cách sửa trong [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c):**
  - Thêm hash không phân biệt hoa/thường `stat_path_h1_ci()` / `stat_path_h2_ci()` riêng cho `neg_stat_ht` & `pos_stat_ht` (giữ nguyên `neg_stat_hash2` cho VFD).
  - Nâng `HF_POS_STAT_PROBE = 8u`, quét trọn 8 slot trong `pos_stat_lookup()` (bỏ dừng sớm `e->h1 == 0`), cấm entry unpinned ghi đè entry `pinned`.
  - Xóa hoàn toàn `path_is_direct_child_of_prewarmed()` / `g_prewarmed_dirs` — mọi miss trong `hf_stat()` đều fallback về `stat()` thật.
  - Sửa `bh3_prewarm_stat_cache_once()`: thêm `"files/assets/Audio/GeneratedSoundBanks/Android"`, đọc `fsDirRead` tới `got <= 0`, bỏ qua file `file_size <= 0`, gán `0666`/`0777` & `st_mtime_sec = 1700000000LL`, và log mẫu `sample=...` để kiểm chứng.
  - Giữ nguyên toàn bộ tối ưu khác của Build #14 (`64×256 KB` pcache, `.imy` VFD, 3-core ETC2, tắt `render_diag.log`, 1-shot `tex_probe`).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,139,878 B` / `2.04 MB`, `2027-01-01 14:19:17`).

### Test #14b Ground-Truth Analysis & Build #15 (2027-01-01)
- **Kết quả đã kiểm chứng trên Switch thật (Test #14b):**
  - Lỗi treo `Updating settings... 0.00 %` đã **hết 100%**. `miss_sh=0`, `shader_miss.log=0 B`, `drop=0`, `fmtm=0`, `fb_tex=0`, `astc0=0`, `askip=0`, `ngl=0`, `0` crash.
  - **Stat pre-warmer OK:** `[io/STAT-PREWARM] cached 842 entries across 4 dirs in 26 ms`.
  - **ETC2 song song 3 nhân OK (-31–32%):** Stage 1 `etc2` `2.31s → 1.59s`; Stage 2 `etc2` `2.15s → 1.47s`.
  - **Probe ground-truth (`logs/tex_probe.txt` + 9 ảnh `probe_*.ppm`):** Toàn bộ **9/9 texture đọc ngược từ VRAM đều sạch 100%**, `dec_head == gpu_head` khớp từng byte, không chồng lấn `img_pool`, vertex `v[0..5]` / index / uniform / metadata `shaders.dkpack` / bytecode `ALD` & `TEXS` & `c[0]/c[2]` của `wall`, `sirin_body`, `sirin_hair`, `clean_ctrl` đều sạch → lỗi hình học bị kéo giãn + tường tím magenta + moiré đến từ **một draw cụ thể lúc chạy trên GPU hoặc dữ liệu đỉnh/descriptor/texture khác chưa nằm trong 4 draw probe**.
  - **Hồi quy I/O được phát hiện từ `runtime.log`:** `pcache` `64 × 256 KB` khiến lượng đọc SD tăng gần **2×** (Stage 1: `314 → 594.4 MB`, `total` `21.94s → 24.09s`; Stage 2: `214 → 435.1 MB`, `total` `17.43s → 19.52s`) do thiếu slot và khuếch đại đọc 4× với random read nhỏ.
- **Thay đổi trong Build #15:**
  1. **Sửa hồi quy SD I/O & mở rộng stat pre-warm ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):**
     - Hoàn nguyên `pcache` về **`256 × 64 KB`** (`16 MB`, `HF_PCACHE_MAX_READ = 256 KB`) để cắt lượng đọc SD về mức tối ưu.
     - Mở rộng `kPrewarmDirs` lên `12` thư mục asset chỉ đọc (kèm trần an toàn `total_ents >= 2500`, vẫn giữ `file_size > 0`, `0666`/`0777`, `mtime=1700000000`, tuyệt đối không trả giả `ENOENT`).
     - Bỏ qua `fstat()` thừa trong `hf_fopen()` khi `pos_stat_lookup()` đã có sẵn kích thước file thường.
  2. **Gia cố memory barrier ETC2 3 nhân ([dk_etc2.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_etc2.c)):**
     - Thêm `__asm__ volatile("dsb sy" ::: "memory");` sau `etc2_process_chunks()` trên cả worker thread và GL thread để đảm bảo ghi `CpuUncached` (write-combining) xả sạch trước khi GPU đọc staging.
  3. **Ghi log đầy đủ các stub TransformFeedback / Compute / Indirect ([dk_egl.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_egl.c)):**
     - Thêm wrapper `[dkgles3/NOOP-CALL]` cho `glBeginTransformFeedback`, `glEndTransformFeedback`, `glTransformFeedbackVaryings`, `glBindTransformFeedback`, `glGenTransformFeedbacks`, `glDeleteTransformFeedbacks` và nối lại `glBindImageTexture`, `glDispatchCompute*`, `glDraw*Indirect` vào các hàm có log sẵn trong `dk_ue4_ext.c`.
  4. **Mini-RenderDoc Combat Frame Auditor 1-shot ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_core.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_core.c), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - Thay `probe_capture_target_draw` (chỉ bắt 4 shader cứng) bằng `dkgles_audit_begin_frame` / `audit_on_clear_color` / `audit_on_draw_indexed` / `dkgles_audit_end_frame`.
     - Chạy **1 lần duy nhất** ở `combat_enter_frame + 240`, khóa vào 3D scene FBO (`1280×720` có depth), quét **toàn bộ** index + vertex (`in_POSITION0`, `in_TEXCOORD0`, `NaN`/`huge`/`oob`/`f16`) cho mọi draw `count >= 1000`, đọc ngược framebuffer theo 4 dải `1280×180` (xuống mẫu `320×180`) diff trước/sau từng draw `count >= 3000` (tối đa 32 draw), xác minh byte-for-byte `img_descs[]` trên GPU qua `dkCmdBufCopyBuffer`, và tự động dump `audit_d*_before.ppm`, `audit_d*_after.ppm`, `audit_d*_b*_t*.ppm`, `audit_final.ppm` + `logs/frame_audit.txt` cho tối đa 6 draw nghi vấn (magenta/moiré/changed lớn/NaN/huge/OOB).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, `Makefile` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` (0 Mesa/Vulkan) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,148,070 B` / `2.05 MB`).

### Test #15 Ground-Truth (`logs/frame_audit.txt`) & Build #16 — Sửa tận gốc lỗi VBO/IBO Desync (2027-01-01)
- **Bằng chứng xác thực từ Test #15 trên Switch thật (`logs/frame_audit.txt`, `logs/runtime.log`):**
  - Stat pre-warmer mở rộng: `cached 2383 entries across 8 dirs in 57 ms` → boot `fr=374` giảm một nửa (`9.11s → 4.59s`, `stat` `1,627 → 53`, hết sạch stall `fr=379` & `fr=638`).
  - Hoàn nguyên `pcache 256 × 64 KB`: Stage 1 SD read **`594.4 → 314.2 MB`** (`24.09s → 22.47s`), Stage 2 SD read **`435.1 → 214.3 MB`** (`19.52s → 17.62s`).
  - `0` crash, `miss_sh=0`, `0` `[dkgles3/NOOP-CALL]`, **toàn bộ `img_descs[]` khớp GPU 100% (`desc_ok=1`)**, **8/8 texture PNG đọc ngược từ VRAM sạch 100%**.
  - **Thủ phạm chính được bắt quả tang trong `frame_audit.txt` (`frame=1418`):**
    - `D#06` (`vbo=278`, `upd=2`, `gpu_off=0x225200`, `139 KB`): `uv=[-65344..64128]`, `hugeU=663`.
    - `D#12` (`vbo=270`, `upd=2`, `gpu_off=0x2a8d00`, `160 KB`): `pos=[-4.79e29..1.12e16]`, **`nanP=1674`**, `hugeP=153`, `uv=[-65440..63552]`, `hugeU=661`.
    - `D#15` (`vbo=207`, `upd=2`, `gpu_off=0x49d200`, `39 KB`): `uv=[-64480..58144]`, `hugeU=356`.
    - `D#32`/`D#33`: `pos=[0..1]`, `uv=[-62976..64992]` (byte của buffer cũ bị đọc lại thành `GL_HALF_FLOAT`).
  - **Cơ chế bug (`dk_resources.c` + `dk_core.c`):**
    1. Buffer `32 KB..512 KB` được cấp `gpu_off` trong `data_pools[0]` ở `upd=1`, sau đó bị tái sử dụng / cập nhật lần 2 (`upd=2`).
    2. `dkgles_get_buffer_gpu()` rẽ vào staging-ring fast path (`update_count >= 2 && size <= 512 KB`), ghi vào `stage_gpu` và xóa `dirty=0` **mà không cập nhật `data_pools + gpu_off`**.
    3. Bộ quét định kỳ mỗi 300 frame (`dk_core.c:1425`, chạy đúng ở `frame=1200` sau khi load Stage 1 & `frame=2100` sau khi load Stage 2) và `dkgles_do_reclaim_on_gl_thread()` (`dk_core.c:277`) chỉ kiểm tra `!b->dirty && b->gpu_off != UINT32_MAX && b->gpu_cap >= b->size` rồi **free mất `b->cpu_shadow`**.
    4. Frame kế tiếp, `dkgles_get_buffer_gpu()` thấy `!b->cpu_shadow` nên trả lại vùng `data_pools + gpu_off` cũ chứa dữ liệu mesh/index rác → hình học nổ tung, tam giác kéo giãn, UV `±65504`, IBO rác (`sirin` `ibo=552`/`558`).
    5. Ngoài ra: `glBufferData(sz, NULL)` tăng `update_count` oan đẩy buffer tĩnh sang `upd=2`; `dkCmdBufCopyBuffer` dùng `DkBarrier_Fragments` thay vì `DkBarrier_Full`.
- **Thay đổi trong Build #16:**
  1. **Thêm cờ `gpu_synced` và khóa chặt vòng đời shadow/VRAM ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c), [dk_core.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_core.c), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - `DkGlesBuffer.gpu_synced` chỉ bằng `1` khi `data_pools + gpu_off` thật sự chứa bản mới nhất; bị xóa về `0` ở mọi `BufferData`, `BufferSubData`, `FlushMappedBufferRange`, `UnmapBuffer`, `CopyBufferSubData`, `buf_try_claim_pbo_scratch` và nhánh staging ring.
     - `dkgles_get_buffer_gpu()` yêu cầu `b->gpu_synced` trước khi trả `data_pools + gpu_off`; `buf_ensure_cpu_shadow()` kiểm tra `if (!b->gpu_synced) return;`; `emu_3x` trong `prepare_draw()` kiểm tra `vb->gpu_synced`.
     - Đổi ngưỡng staging-ring fast path thành `update_count >= 3 && size <= 1024 KB` và **defer-free `gpu_off` cũ ngay lập tức** khi chuyển sang staging ring để không bao giờ còn địa chỉ VRAM cũ.
     - Nhánh `glBufferData`: chỉ tăng `update_count` khi `data != NULL`; defer-free `gpu_off` cũ nếu `update_count < 3` để ghi thẳng CPU `memcpy` vào block mới sạch sẽ (`if (newly_alloced)`).
     - Nhánh copy `data_pools` (`!newly_alloced`): nâng `DkBarrier_Fragments` → **`DkBarrier_Full`** trước `dkCmdBufCopyBuffer`; nhánh fallback không có staging gọi `dkgles_flush_midframe()` trước CPU `memcpy`.
     - Cả `dkgles_do_reclaim_on_gl_thread()` và quét 300 frame chỉ được phép giải phóng `cpu_shadow` khi `b->gpu_synced && !b->dirty && !b->mapped && b->gpu_off != UINT32_MAX && b->gpu_cap >= b->size && b->gpu_copy_frame == 0`.
  2. **Tắt auditor 1-shot ([dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - Thêm `return;` đầu `dkgles_audit_begin_frame()` để bỏ spike `1.9s` trong màn chơi sau khi đã bắt được nguyên nhân.
  3. **Tối ưu I/O mở file ở buồng lái `fr=730/731` & load stage ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):**
     - Mở rộng `is_poolable_asset_path()` thêm `.bytes`, `.asb`, `.resS`, `.resource`, `.assets`, `.acb`, `.awb`, `.wem`, `.bnk`.
     - `vfd_open_readonly()` tra `pos_stat_lookup()` trước khi gọi `fstat()` thật trên SD.
     - `hf_open()` / `hf_open64()` / `hf_open_2()` bỏ qua lần gọi `open()` thứ 2 trùng lặp trên SD khi `vfd_open_readonly()` đã trả `-1` (vẫn giữ nguyên fallback `res_alt` / `apkfs`).
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,148,070 B` / `2.05 MB`, `2027-01-01 15:14:27`).

### Test #16 Verification & Build #17 — Tối ưu hiệu năng gameplay, Triple Buffering, EMC 1600 MHz & Adaptive Read-Ahead (2027-01-01)
- **Kết quả đã kiểm chứng từ Test #16 trên Switch thật (`logs/runtime.log`, `logs/perf.csv`):**
  - Lỗi texture / nổ polygon đã **được khắc phục** (`0` crash, `miss_sh=0`, `shader_miss.log=0 B`).
  - Các nguyên nhân gây tụt FPS & khựng buồng lái được đo ra:
    1. **Hồi quy gameplay + phình `data_pool[1]` của Build #16:** `dk_glBufferData` bỏ qua `usage` hint trong khi nâng ngưỡng staging ring lên `update_count >= 3 && <= 1024 KB` khiến mọi buffer `GL_DYNAMIC_DRAW`/`GL_STREAM_DRAW` ở frame 1–2 bị đẩy vào `data_pools` (`DkBarrier_Full` giữa pass), đẩy `data` từ `14/32 MB → 32/64 MB` và Stage 3 RAM lên `3,079/3,189 MB` (`[mmap/ERR] memalign 16 MB`), đồng thời `staging_peak` vọt lên `6.26 MB`.
    2. **Double buffering (`DK_FB_COUNT=2`):** frame chiến đấu `33.5–35.0 ms` bị vsync ép xuống `50.0 ms` (`20 FPS`).
    3. **Băng thông EMC thấp:** `1331 MHz` handheld thay vì `1600 MHz` docked stock.
    4. **Bind vertex buffer từng slot:** `prepare_draw` gọi `dkCmdBufBindVtxBuffers(..., 1)` trong vòng lặp thay vì 1 lệnh batch.
    5. **Buồng lái `fr=734/735` & load stage (`314 MB` / `214 MB`):** `pcache_read_locked` gửi từng IPC `64 KB` rời rạc ngay cả khi đọc tuần tự; `hf_perf.c` chưa in `gpu_ms`/`cpu_pct` và chưa gọi `dkgles_perf_log_and_reset()`.
- **Thay đổi trong Build #17:**
  1. **Tôn trọng `usage` hint & giữ an toàn `gpu_synced` ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c)):**
     - Thêm `DkGlesBuffer.is_dynamic_usage` (`GL_STREAM_*` / `GL_DYNAMIC_*`).
     - Fast path staging ring: `(b->is_dynamic_usage || b->update_count >= 3) && b->size <= 512 KB` (giữ nguyên toàn bộ chốt an toàn `gpu_synced` và defer-free `gpu_off` cũ).
     - `dk_glBufferData`: defer-free `gpu_off` khi `update_count < 3 || (is_dynamic_usage && sz <= 512 KB)`.
  2. **Triple buffering cân bằng RAM ([dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [dk_core.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_core.c), [dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - `DK_FB_COUNT` `2 → 3`, `DK_CMDMEM_SIZE` `2 MB → 1.5 MB`, `DK_STAGING_SIZE` `8 MB → 6 MB`, ngưỡng flush `do_draw_indexed_locked` `1024 KB → 768 KB`.
     - Sửa cấp phát `g_dk.ts_off` theo `align_up32(DK_FB_COUNT * 32u, 64u)` (`128 B`) để tránh tràn slot timestamp thứ 3.
  3. **Batch vertex buffer bind ([dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - Thay vòng lặp `dkCmdBufBindVtxBuffers(cmdbuf, s, &exts[s], 1)` bằng 1 lệnh `dkCmdBufBindVtxBuffers(cmdbuf, 0, exts, nbind)`.
  4. **Nâng EMC lên `1600 MHz` docked stock ([nx_clocks.c](file:///e:/!port/Honkai%20Impact%203rd/source/nx_clocks.c)):**
     - Mở session `PcvModuleId_EMC` thường trực (bỏ mở/đóng mỗi giây trong `nx_clocks_get_live`), đặt `NX_SAFE_EMC_HZ = 1600000000u` khi `cur_emc < 1600 MHz`, và khôi phục `g_orig_emc_hz` khi thoát.
  5. **Telemetry GPU/CPU chi tiết ([hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c)):**
     - In thêm `gpu=%.1fms(%.0f%%) cpu=%.0f%%` vào dòng `[perf]` mỗi giây và gọi `dkgles_perf_log_and_reset()` mỗi 5 giây (`draw/prep/buf/tex/uni/swap/gpuWait/dyn/mid`).
  6. **Adaptive Sequential Coalescing cho `pcache` ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):**
     - Giữ nguyên cache `256 × 64 KB` cho random read; khi phát hiện đọc tuần tự hoặc đa khối (`want > 64 KB - rel`), gộp tối đa `4 × 64 KB = 256 KB` trong **1 lần `lseek+read` IPC** qua buffer BSS `g_pcache_seq_tmp` rồi phân phối vào các slot LRU riêng biệt.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,156,262 B` / `2.06 MB`, `2027-01-01 15:27:55`).

### Test #16/`crash1.log` + Test #17/`crash.log` & Build #18 — Ẩn lại nút di chuyển ảo & Sửa tận gốc OOM crash Stage 3–4 (2027-01-01)
- **Kết quả hiệu năng Test #17 đã kiểm chứng (`logs/runtime.log`):**
  - `clk=1785/460/1600MHz` hoạt động tốt; `0` lỗi texture, `miss_sh=0`, `shader_miss.log=0 B`.
  - **Stage 1:** `25.8 → 32–36 FPS` (`draw=2.5–3.3ms`, `gpuWait=14–17ms`, `mid=0`).
  - **Stage 2:** `27.5 → 38–48 FPS` (`47.9 FPS` peak, `mid=0`).
  - **Stage 3:** `21–26 → 27–39.5 FPS` (`draws=316–557`).
  - **Buồng lái I/O:** `fr=773` `1265ms → 1003ms` (`miss 804 → 343`), `fr=774` `1019ms → 878ms` (`miss 498 → 312`); Stage 2 load `17.05s → 16.43s`.
- **2 nguyên nhân gốc được xác định chính xác:**
  1. **Crash Stage 3–4 (`crash1.log` Test #16 & `crash.log` Test #17) = 100% OOM (`memalign(16.00 MB) failed!` → `libil2cpp.so` NULL deref):**
     - `crash1.log` (Stage 3, `fr=5258`): `RAM=3079/3189MB`, `VRAM=464/480MB`, `data=32/64MB` → `libil2cpp.so+0x5eb0518` (`far=0x0`).
     - `crash.log` (Stage 4, `fr=6965`): `RAM=3056/3189MB`, `VRAM=386/392MB` (9× `dk_pool_init pre-check OOM (32 MB)`), `data=24/64MB` → `libil2cpp.so+0x5e89dfc` (`far=0x28`).
     - `hf_ue4_notify_low_memory()` trong `ue4_jni.h` là hàm rỗng nên `UnityPlayer.nativeLowMemory ()V` chưa bao giờ được gọi.
     - `mip_drop` trong `dk_resources.c` chỉ cắt `> 1024 px` (`mipdrop=0(-0MB)`), trong khi SW-decoded ETC2 `1024×1024` + mipmaps tốn `5.3 MB`/texture.
     - `hf_mmap()` ép align `64 KB` không có fallback `4 KB`, không giải phóng `16 MB` `g_pcache_slab` khi OOM, còn `dkgles_emergency_reclaim()` gọi từ worker thread bị timeout `375 ms`.
     - `DK_IMG_OVERFLOW_SIZE`/`DK_DATA_OVERFLOW_SIZE` quá lớn (`32 MB`).
  2. **Nút di chuyển ảo hiện lại trong Build #16/#17:**
     - Build #16 giải phóng `cpu_shadow` cho buffer tĩnh (`!is_dynamic_usage && upd<=2 && >=4096 B`), bao gồm IBO/VBO UI tĩnh của Unity.
     - Cả `do_draw_indexed_locked()` (`dk_draw.c`) và `filter_combat_joystick_quads()` (`dk_draw.c`) chỉ đọc `cpu_shadow` mà không fallback sang `data_pools[pool].cpu_base + gpu_off`, khiến việc ẩn joystick tự ngừng.
- **Thay đổi trong Build #18:**
  1. **Ẩn lại nút di chuyển ảo ([dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c)):**
     - `do_draw_indexed_locked()`: fallback `cpu_idx` sang `data_pools[ib->gpu_pool].cpu_base + ib->gpu_off + first_idx * esz` khi `!ib->cpu_shadow && ib->gpu_synced && ib->gpu_copy_frame == 0`.
     - `filter_combat_joystick_quads()`: thêm hỗ trợ `a->use_binding` (`vao->bindings[a->binding_idx]`) và fallback `vbase` sang `data_pools[vb->gpu_pool].cpu_base + vb->gpu_off`.
  2. **Nối `UnityPlayer.nativeLowMemory()` ([bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c), [ue4_jni.h](file:///e:/!port/Honkai%20Impact%203rd/source/ue4_jni.h), [hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c)):**
     - Capture `nativeLowMemory` trong `jni_RegisterNatives`; thay stub rỗng bằng cờ atomic `hf_ue4_notify_low_memory()`; gọi an toàn trên Unity main thread trong `bh3_unity_step_frame()` (cooldown 15s) khi `RAM >= 2,450 MB` hoặc khi `hf_mmap()` gặp OOM.
  3. **Dynamic VRAM `mip_drop` + thu nhỏ overflow pool ([dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c), [dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h)):**
     - Khi `img_used >= 160 MB || img_total >= 256 MB`, hạ `max_dim` từ `1024 → 512 px` cho texture mipmapped (`levels >= 2`) nén/SW-ETC2 (texture UI `levels == 1` giữ nguyên 100%).
     - Giảm `DK_IMG_OVERFLOW_SIZE` và `DK_DATA_OVERFLOW_SIZE` từ `32 MB → 16 MB`.
     - Nâng `DK_MAX_GPFIFO_EST` từ `2048 → 3072` (giảm `mid=11` trên frame `500+` draws ở Stage 3).
  4. **Chống OOM đa tầng cho `hf_mmap()` ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c)):**
     - Tier 1: fallback `memalign(4 KB, plen)` khi align `64 KB` thất bại.
     - Tier 2: thêm `pcache_release_slab_for_oom()` giải phóng ngay `16 MB` `g_pcache_slab` (an toàn từ mọi thread, không deadlock, giữ `g_pcache_slab_tried = 1` để không cấp phát lại tức thì).
     - Tier 3: gọi `hf_ue4_notify_low_memory()` + `dkgles_emergency_reclaim()` + `hf_mmap_drain_cache()` rồi thử lại `64 KB` / `4 KB`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,156,262 B` / `2.06 MB`, `2027-01-01 15:55:56`).

### Test #18 (`logs/crash.log`) & Build #19 — Bật Real Horizon OS Stop-The-World Boehm GC (2027-01-01)
- **Kết quả xác minh từ Test #18 trên Switch thật (`409s`, `11,152` frames, `32–57.6 FPS`):**
  - **Nút di chuyển ảo đã ẩn lại:** `[hud/joy] hid 2/16`, `81/448`, `3/9` quads xuyên suốt màn chơi.
  - `nativeLowMemory()` được gọi 15 lần (`fr=3499..10891`), `dkgles3` đã reclaim được `img_pool[6..13]` (`-128 MB`) + `data_pool[1]` (`-16 MB`).
  - **Nguyên nhân gốc của OOM Stage 5 (`memalign(16.00 MB) failed!` → `libil2cpp.so+0x5eb0530` NULL deref):**
    - `source/hf_imports.c` vẫn khóa cứng **`GC_dont_gc = 1000`** (`libil2cpp.so+0x103f2d20`) do workaround cũ (Horizon OS không có POSIX async `pthread_kill`).
    - Vì Boehm GC **chưa từng thu gom rác** suốt `409s`, `mm=` phình một chiều (`488 → 920 → 1,108 → 1,263 → 1,332 → 1,367 MB`) và các wrapper C# (`Texture2D`/`AssetBundle`/`Mesh`) của Stages 1–4 vẫn sống, khiến `Resources.UnloadUnusedAssets()` không thể giải phóng `294–421 MB` VRAM (`raw=2,492`).
- **Thay đổi trong Build #19 (100% Real Stop-The-World Boehm GC trên Horizon OS):**
  1. **Lock-free thread registry ([libc_shim.h](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.h), [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c), [bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c), [bh3_server70.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_server70.c), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c)):**
     - Thêm `g_gc_thr_map[256]` + `g_gc_paused_regs[256][31]` (không mutex, không `malloc`).
     - Đăng ký / hủy đăng ký toàn bộ thread thực thi game (`hf_thread_trampoline`, main thread trong `bh3_unity_preload_and_boot`, `bh3_handler_thread_fn`, `bh3_watchdog_fn`, `bh3_server70_thread`) kèm `Handle` và stack bounds thực từ `svcQueryMemory`.
  2. **Disassembly-verified Stop-The-World bridge + `GC_push_other_roots` ([hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c)):**
     - Kiểm tra **16/16 instruction guards** (`6` bridge + `10` real-gc) ngay khi nạp `libil2cpp.so`. Đạt đủ 16/16 → bật `g_bh3_real_gc_ok = 1` và **giữ `GC_dont_gc = 0`** (chỉ fallback `GC_dont_gc=1000` nếu guard trượt).
     - `suspend_sig`: cài hook `GC_push_other_roots` (`0x0ff8d6d8`, chain callback cũ), tạm dừng thread bằng `svcSetThreadActivity(th, ThreadActivity_Paused)`, đọc GPRs + `sp/fp/lr` qua `svcGetThreadContext3`, cập nhật `stop_info.stack_ptr` (`gcp+24`), `stack_end` (`gcp+40` nếu `flags & 4`), và `last_stop_count` (`gcp+16`), rồi `hf_sem_post(ack_sem)`. **Không log / không `malloc` / không lock** trong nhánh `suspend`/`restart` để tránh deadlock tuyệt đối.
     - `bh3_gc_push_other_roots()`: quét `g_gc_paused_regs` nằm trong `[GC_least_plausible_heap_addr, GC_greatest_plausible_heap_addr)` và gọi `GC_push_one` (`0x05f0f238`).
     - `restart_sig`: ghi `last_stop_count | 1u`, xóa `g_gc_paused_regs`, gọi `svcSetThreadActivity(th, ThreadActivity_Runnable)` và post `ack_sem` nếu `gate != 0`.
  3. **GC telemetry ([hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c)):**
     - Ghi `[gc/stats] stops=%u paused=%u fail=%u regs=%u untr=%u` mỗi 5s khi `stops > 0`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,160,358 B` / `2.06 MB`, `2027-01-01 16:24:18`).

### Build #20 — Sửa cắt chữ câu thoại & ẩn triệt để nút di chuyển ảo khi gạt cần (2027-01-01)
- **Nguyên nhân gốc 2 lỗi UI từ ảnh Test #19:**
  1. **Chữ đầu câu thoại bị cắt (`"Kiana" → "na"`, `"I think..." → "nk..."`):** **100% do bản port** (`filter_combat_joystick_quads()` trong `dk_draw.c`), không phải lỗi game gốc. Bộ lọc cũ xóa mọi quad UI nằm trong `px <= 280, py <= 380` mà không loại trừ font atlas (`DkImageFormat_R8_Unorm`) hay glyph nhỏ → xóa thẳng `81/448` chữ cái ở mép trái.
  2. **Nút di chuyển ảo vẫn hiện khi di chuyển bằng Joy-Con trái:** tâm chạm ảo cũ `(155, 565) r=70` kéo vòng ngoài/mũi tên joystick vượt quá `px = 280`, làm hủy điều kiện ẩn; ngoài ra bộ lọc cũ bỏ qua mesh tam giác không chia hết cho 6 (`count % 6 != 0`), bỏ qua `basevertex`, và giới hạn `count <= 4096`.
- **Thay đổi trong Build #20:**
  1. **[main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c):** dời tâm chạm Left Stick từ `(155, 565) r=70` → **`(110, 610) r=55`**, xuất global `g_bh3_ls_active`.
  2. **[dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c):**
     - Bỏ qua ngay mọi draw có `sampler[0]` bind texture `DkImageFormat_R8_Unorm` (Unity `UI.Text` font atlas), và thêm guard giữ mọi quad nhỏ `< 46×46 px` (chống cắt bitmap font không phải `R8`).
     - Nâng `s_filt_idx` và trần `count` từ `4096 → 16384`; truyền `basevertex`; hỗ trợ cả quad (`step=6`) lẫn triangle/radial mesh (`step=3`).
     - Lọc theo tâm + kích thước: `qw,qh <= 420`, tâm `cx ∈ [-40..305], cy ∈ [-40..350]`, biên `[-120..440] × [-120..460]`, chừa mép trái thanh HP (`!(qh < 40 && max_px > 300)`).
     - Ghi tối đa 8 dòng `[hud/joy-miss]` khi `g_bh3_ls_active == 1` nếu còn bất kỳ phần tử non-font nào lọt ngoài vùng lọc.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,160,358 B` / `2.06 MB`, `2027-01-01 16:40:33`).

### Test #20 Verification (STW Boehm GC ĐỘT PHÁ) & Build #21 — Khôi phục tâm Joy-Con trái `(155, 565) r=85` (2027-01-01)
- **Kết quả kiểm chứng từ Test #20 (`193.5s`, `0` crash, `shader_miss.log=0 B`):**
  - **Real Horizon OS Stop-The-World Boehm GC hoạt động 100%:** `stops=549 paused=549 fail=0 regs=662 untr=0`.
  - **`mm=` phẳng hoàn toàn ở `543 MB`** (giảm từ `1,367 MB` của Test #18 — tiết kiệm **`>820 MB`!**), **`RAM=2,089/3,189 MB`** (dư **`1.1 GB`**!), `nativeLowMemory` thậm chí chưa cần kích hoạt lần nào.
  - **FPS:** `31.2–43.2 FPS` ổn định (`VRAM=357/368 MB`).
  - **UI:** `[hud/joy] hid 1/1 prims` — nút di chuyển ảo đã ẩn hẳn; `[hud/joy-miss]` chỉ bắt trúng thanh HP ở `cx=360..405, cy=21..56`.
- **Nguyên nhân lệch hướng Joy-Con trái:**
  - Build #20 dời tâm chạm về `(110, 610) r=55`, bị lệch `(-45, +45)` px so với tâm `MovePad` thực tế của game (`~(155, 565)`).
- **Thay đổi trong Build #21:**
  1. **[main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c):** khôi phục tâm chạm Left Stick **`(155.0f, 565.0f)`** với bán kính **`85.0f`** (vẫn nằm trọn trong vùng ẩn joystick của Build #20 `cx<=305, cy<=350`, biên `440×460`) và đổi sang **circular radial deadzone (`mag > 0.14f`)** rescaled mượt về `[0..1]`.
  2. **[dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c):** loại thanh HP (`!(cy_px < 70.0f && cx_px > 300.0f)`) khỏi log `[hud/joy-miss]`.
- **Kết quả build:** `tools/build_switch.ps1` **EXIT 0**, `0` lỗi, `0` cảnh báo, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,160,358 B` / `2.06 MB`, `2027-01-01 16:47:11`).

### Test #21 Analysis & Build #22 (`PGO=gen`) — Sửa nút `Leave`, chống đơ cứng STW Boehm GC & tích hợp GCC 16.1.0 PGO (2027-01-01)
- **Nguyên nhân gốc 2 lỗi từ Test #21 (`logs/runtime.log` + ảnh màn `1-1 Urgent Mission`):**
  1. **Nút `Leave` bị mất thân giữa (chỉ còn 2 đầu xanh):** `g_bh3_in_combat_hud` vẫn bằng `1` trên màn hình Victory; `filter_combat_joystick_quads()` xóa nhầm mảnh 9-slice nằm ngang của nút `Leave` (`aspect ≈ 2.93`).
  2. **Đơ cứng máy phải force shutdown (KHÔNG PHẢI tràn RAM!):** log dừng đúng sau `[282210.3ms] data_pool[1] expanded +16 MB` khi **`RAM=2,244/3,189 MB` (còn trống `945 MB`!)**, `mm=560 MB` phẳng, `stops=775 paused=775 fail=0`. Nguyên nhân thực sự là **AB-BA kernel-pause deadlock**: thread IL2CPP gọi `svcSetThreadActivity(MainThread, Paused)` đúng lúc `MainThread` đang giữ lock `deko3d`/`nvdrv`/`malloc`/`g_log_mtx`/`clock_gettime`, trong khi `hf_sem_timedwait()` cũng gọi `clock_gettime(CLOCK_REALTIME)` trước `hf_sem_trywait()`.
- **Thay đổi trong Build #22:**
  1. **Sửa nút `Leave` ([dk_draw.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_draw.c), [bh3_missing_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_missing_imports.c), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c)):**
     - Thêm điều kiện tỉ lệ gần vuông `is_square_like = (step != 6) || (qw <= qh * 1.85f && qh <= qw * 1.85f)` trong `filter_combat_joystick_quads()` để không bao giờ xóa nút chữ nhật ngang (`Leave`/`Skip`/`Retry`).
     - Reset `g_bh3_in_combat_hud = 0` khi gặp log `LevelWin`/`LevelEnd`/`StageEnd`/`Victory`/`WinPage`/`Settlement`.
  2. **Chống đơ cứng STW Boehm GC ([libc_shim.h](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.h), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c), [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c), [dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [hf_log.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_log.c)):**
     - Lockless fast path `if (hf_sem_trywait(s) == 0) return 0;` đặt ngay đầu `hf_sem_timedwait()`.
     - Thêm cờ atomic `in_crit` theo từng thread (`hf_gc_crit_enter()` / `hf_gc_crit_exit()` qua TLS `g_tls_gc_slot`), bọc toàn bộ `DK_LOCK`/`DK_UNLOCK`, `hf_malloc`/`hf_calloc`/`hf_realloc`/`hf_memalign`/`hf_free`, `hf_mmap`, `hf_clock_gettime`, `hf_log_*`, và macro `mutexLock`/`mutexUnlock` trong `libc_shim.c`.
     - Trong `hf_pthread_kill(suspend_sig)`: đợi `in_crit == 0` trước khi `svcSetThreadActivity(Paused)`; sau khi pause **kiểm tra lại `in_crit`** (nếu lọt race window thì lập tức `Runnable` rồi retry tối đa 40 lần; nếu vẫn kẹt trong I/O dài thì bỏ qua an toàn, không giữ thread ở trạng thái pause).
  3. **GCC 16.1.0 PGO (`PGO=gen`/`use`) + static branch hints ([Makefile](file:///e:/!port/Honkai%20Impact%203rd/Makefile), [main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c), [build_switch.ps1](file:///e:/!port/Honkai%20Impact%203rd/tools/build_switch.ps1), [dk_resources.c](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_resources.c)):**
     - Thêm `DK_LIKELY`/`DK_UNLIKELY` trên hot path `dkgles_get_buffer_gpu` và `filter_combat_joystick_quads`.
     - Thêm chế độ `PGO=gen` (`-fprofile-generate=/switch/Honkai-Impact-3rd-nx/pgo -fprofile-update=atomic -lgcov`) và `PGO=use` (`-fprofile-use=../../.tmp/pgo -fprofile-correction -fbranch-probabilities -fvpt -funroll-loops -fpeel-loops -ftracer`), giữ thuần `-ldeko3d`.
     - `main.c` tự tạo thư mục `pgo/` và gọi `__gcov_dump()` định kỳ mỗi 60s + khi thoát sạch.
     - `tools/build_switch.ps1`: sửa đường dẫn `.gcda` do Windows GCC/MSYS2 chèn (`C:/devkitPro/msys2/...` và `\`) ngay trong ELF trước `elf2nro` thành `/switch/Honkai-Impact-3rd-nx/pgo/<name>.gcda` (**`27/27 good, 0 bad`** cả trong ELF lẫn NRO).
- **Kết quả build:** `tools/build_switch.ps1 clean && PGO=gen` **EXIT 0**, `0` lỗi, `0` cảnh báo mới, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` (`+ -lgcov` chỉ trong `PGO=gen`) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,803,430 B` / `2.67 MB`, `2027-01-01 17:03:17`).

### Test #22 Analysis & Build #23 (`PGO=gen`) — Gỡ bỏ hoàn toàn `svcSetThreadActivity`, chuyển sang Cooperative Safepoint Boehm GC (2027-01-01)
- **Phân tích nguyên nhân gốc đơ cứng toàn máy Switch (Test #21 `282.2s` & Test #22 `189.7s`):**
  - Toàn bộ Tests #1–#18 (chạy tới `409s`) **không gọi `svcSetThreadActivity`** → hệ điều hành Switch **không bao giờ** đơ cứng.
  - Test #22 (`189.7s`, chuyển cảnh màn 2, `RAM=2,085/3,189 MB`, `mm=559 MB`, `stops=578/578`, `__gcov_dump()` thành công 2 lần ở `frame=812` & `1592`, `38.8–41.2 FPS`) bị đơ sớm hơn Test #21 vì hai lý do:
    1. `svcSetThreadActivity(ThreadActivity_Paused)` kernel-pause thread đang giữ IPC Horizon OS (`nvdrv`/`fsp-srv`/`vi`/`dk_eglSwapBuffers`).
    2. Cơ chế `in_crit` skip của Build #22 cho phép Boehm GC thu gom khi một mutator thread còn đang chạy/load scene màn 2.
- **Thay đổi trong Build #23 (`PGO=gen`):**
  1. **Gỡ sạch `svcSetThreadActivity`, `svcGetThreadContext3`, `g_gc_paused_regs`, `bh3_gc_push_other_roots`, `g_gc_crit_skips` và toàn bộ `hf_gc_crit_enter/exit`** khỏi [libc_shim.h](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.h), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c), [libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c), [dk_internal.h](file:///e:/!port/Honkai%20Impact%203rd/source/dkgles3/dk_internal.h), [hf_log.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_log.c), [main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c). Đã xác minh **0 lời gọi `svcSetThreadActivity`** trong toàn bộ `source/`.
  2. **Cooperative Safepoint Boehm GC ([libc_shim.h](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.h), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c), [bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c), [hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c)):**
     - Xác minh đủ **14/14 guards** (`kBh3DontGcGuards` 4/4 + `kBh3GcGuards` 6/6 + `kBh3CoopGcGuards` 4/4); **luôn đặt `GC_dont_gc = 1000` mặc định** để auto-GC không bao giờ dừng thread bất đồng bộ.
     - Thêm `HfGcParkFrame` (`setjmp` tràn toàn bộ callee-saved regs lên stack của chính thread) + `HF_GC_PARK_ENTER`/`EXIT` với giao thức **Dekker `__ATOMIC_SEQ_CST`** (`g_gc_world_stopped` ↔ `sl->parked`) tại mọi điểm chờ: `hf_usleep`, `hf_nanosleep`, `hf_pthread_mutex_lock` (có fast-path `trylock`), `hf_pthread_cond_wait`, `hf_pthread_cond_timedwait`, `hf_sem_wait` (có fast-path `semaphoreTryWait`), `hf_sem_timedwait` (giữ fast-path `hf_sem_trywait`), `vl_wait_timeout_locked()` ([bh3_vloop.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_vloop.c)), và `bh3_handler_thread_fn()` (`pthread_cond_wait` + `svcSleepThread`).
     - Gọi `bh3_gc_safepoint_collect(f, did_low_mem)` giữa 2 frame ngay trước `g_up.render()` (`frame >= 120`, chu kỳ `4s` khi `mm_anon >= 600 MB`, `10s` khi thấp hơn, retry `1s` sau defer, tối thiểu `500 ms` khi `force_now`). Poll tối đa `60 × 200 µs = 12 ms`; nếu còn bất kỳ thread IL2CPP sống nào chưa park an toàn thì **hủy đợt GC và hoãn sạch** (không bao giờ thu gom khi mutator còn chạy).
     - Khi mọi thread đã park: cập nhật `gcp + 24` (`parked_sp`, và `gcp + 40` khi `flags & 4u`), mở tạm `GC_dont_gc = 0`, gọi `GC_try_to_collect(NULL, 0)` @ `libil2cpp+0x05f0b918`, khôi phục `GC_dont_gc = 1000`, nhả `g_gc_world_stopped = 0`.
     - Cập nhật log `[gc/stats]` in `runs=%u defers=%u parked=%u untr=%u last=%.1fms`.
  3. Giữ nguyên **100% Native `deko3d`** (`Makefile:35` `-ldeko3d -lpng -lz -lnx -lm -lstdc++` + `-lgcov`), toàn bộ fix trước (`Leave`, font thoại, Joy-Con `(155,565) r=85`, `DK_LIKELY`/`UNLIKELY`), và `PGO=gen` patcher (`27/27` đường dẫn `.gcda` sạch).
- **Kết quả build:** `tools/build_switch.ps1 clean; tools/build_switch.ps1 PGO=gen` **EXIT 0**, `0` lỗi, `PGO_PATCHED=27`, binary scan `good=27 bad=1` (1 match là chuỗi log `[pgo] PGO=gen active -> dumping .gcda`) — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,795,238 B` / `2.67 MB`, `2027-01-01 17:19:32`).

### Test #23 Analysis & Build #24 (`PGO=gen`) — Sửa AB-BA Deadlock `GC_mark_thread` trong Cooperative Safepoint Boehm GC (2027-01-01)
- **Nguyên nhân gốc đơ cứng ngay sau logo miHoYo ở Build #23 (`logs/runtime.log` + disassembly `libil2cpp.so`):**
  - `runtime.log` dừng ngay sau `present #0` (`35582.6ms`, logo miHoYo), `perf.csv` có `0` dòng dữ liệu → đơ đúng lúc `bh3_gc_safepoint_collect()` chạy lần đầu tại `frame == 120` (~4s sau `present #0`).
  - Disassembly `libil2cpp.so+0x5f1e470..0x5f1e598` xác minh 2 thread ngủ ở `ra=libil2cpp.so+0x5f1e554` (`0x36770856c0`, `0x365e0c06e0` trong `[thr-wait]`) là **2 parallel marker thread `GC_mark_thread`** của Boehm GC. Chúng **không** nằm trong `GC_threads[256]`, và `GC_try_to_collect()` đánh thức chúng để chạy `GC_do_local_mark()`.
  - Cờ toàn cục `g_gc_world_stopped` của Build #23 trong `hf_gc_park_unpublish()` chặn cả 2 `GC_mark_thread` không được thoát `HF_GC_PARK_EXIT`, trong khi Main thread ngồi chờ chúng xong bên trong `GC_try_to_collect()` → **AB-BA deadlock 100%**, làm `appletMainLoop()` đứng cứng.
  - Ngoài ra, `GC_try_to_collect()` còn gọi `GC_notify_or_invoke_finalizers()` (`0x5f0d3e4`) và khóa spinlock 1-byte `GC_allocate_ml` (`0x103f3660`); nếu thread bị đóng băng giữ mutex khi thoát wait thì có thể deadlock ngược lại.
- **Thay đổi trong Build #24 (`PGO=gen`):**
  1. **Per-thread `sl->frozen` thay cho `g_gc_world_stopped` ([libc_shim.h](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.h), [hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c)):**
     - Chỉ set `frozen = 1` cho tối đa `64` thread IL2CPP sống, không phải self, `!(flags & 1u)` và `known_finished == 0` (`gcp + 33`) lấy từ snapshot `GC_threads[256]`. **`GC_mark_thread`, Python, Wwise và thread phụ Unity không bao giờ bị chặn.**
     - `g_gc_coop_active` chỉ dùng bảo vệ loại trừ lẫn nhau cho collector và `hf_pthread_kill()` — worker thread tuyệt đối không đọc nó.
     - Unfreeze từng thread ngay trong `hf_pthread_kill(restart_sig)` (trước `GC_notify_or_invoke_finalizers()`), kèm safety-net unfreeze toàn bộ snapshot sau khi `GC_try_to_collect()` trả về.
  2. **Nhả mutex an toàn trước khi spin `sl->frozen` ([libc_shim.c](file:///e:/!port/Honkai%20Impact%203rd/source/libc_shim.c), [bh3_vloop.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_vloop.c), [bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c)):**
     - Thêm `HF_GC_PARK_EXIT_MTX(pf, mtx)` (pthread) và `HF_GC_PARK_EXIT_NX(pf, nx_mtx)` (libnx `Mutex`): nếu `sl->frozen != 0`, unlock mutex trước khi ngủ chờ và lock lại sau khi hết đóng băng.
  3. **Guard `GC_allocate_ml` (`0x103f3660`) & verify lại `GC_threads[256]`:**
     - Nâng `kBh3CoopGcGuards` lên 5 guard (**15/15 guards tổng**); hoãn sạch nếu `GC_allocate_ml != 0` hoặc có thread IL2CPP mới xuất hiện ngoài snapshot.
     - Flush log ngay cho 3 lần `run`/`defer` đầu tiên và mọi lần `force_now`.
  4. Xác minh **0 lời gọi `svcSetThreadActivity`**, **0 `g_gc_world_stopped`**, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++` (`+ -lgcov`), `PGO_PATCHED=27` (`good=27 bad=1` là chuỗi log).
- **Kết quả build:** `tools/build_switch.ps1 clean; tools/build_switch.ps1 PGO=gen` **EXIT 0**, `0` lỗi — [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro) (`2,795,238 B` / `2.67 MB`, `2027-01-01 17:30:04`).

### Test #24 Analysis & Build #25 (`PGO=none`) — Chấm dứt nhảy clock RAM `1331 ↔ 1600 MHz` (2027-01-01)
- **Kết quả kiểm chứng từ Test #24 (`logs/runtime.log`, `perf.csv`, `server70.log`):**
  - **Cooperative Safepoint Boehm GC đã qua hẳn bug deadlock:** chạy liên tục **`5m37s` (`336.7s`, `5,580+` frames)**, **`33/33` lần GC chạy sạch** (`untr=0`, `mm=647 MB` phẳng, `RAM=2,369/3,189 MB` dư `820 MB`, `42–58 FPS`, `5/5` `__gcov_dump()`, `0` crash/lỗi).
  - **Nguyên nhân gốc đơ cứng toàn máy Switch (Tests #21, #22, #24):** dòng cuối `L4528` (`336735.8ms`, `frame_ms=288.9ms >= 200ms`, `GPU=77–100%`, `CPU=95%`) kích hoạt `hf_perf.c` gọi `nx_clocks_set_boot_boost(1)` → `nx_clocks_apply_game()` → `clkrstSetClockRate(&g_emc_sess, 1600 MHz)`. Từ Build #17 ép `EMC=1600 MHz`, `bh3_watchdog_fn` (1 Hz), `hf_perf.c` (mỗi khung `>=200ms`), `nx_clocks_maintain()` và `appletSetCpuBoostMode(FastLoad)` liên tục giành quyền với HOS/`sys-clk` (handheld `1331 MHz`), khiến RAM LPDDR4 bị ép đổi xung **`1331 ↔ 1600 MHz` liên tục** → treo cứng memory controller/kernel dưới tải cao.
- **Thay đổi trong Build #25 (`PGO=none`, bảo vệ phần cứng & thẻ SD):**
  1. **[nx_clocks.c](file:///e:/!port/Honkai%20Impact%203rd/source/nx_clocks.c):**
     - **Tuyệt đối không ghi `PcvModuleId_EMC`** (`g_emc_sess` chỉ mở read-only để đọc telemetry `emc_mhz`; gỡ bỏ `NX_SAFE_EMC_HZ` và cả restore EMC trong `nx_clocks_shutdown()`).
     - Đưa `NX_SAFE_CPU_HZ` về mức an toàn **`1581 MHz`**, GPU **`460.8 MHz`**; xóa `NX_BOOT_CPU_HZ`; biến `nx_clocks_set_boot_boost()` và `nx_clocks_set_fastload()` thành no-op (0 lời gọi `appletSetCpuBoostMode`).
     - `nx_clocks_apply_game()` chỉ set CPU/GPU khi lệch `>20 MHz`; `nx_clocks_maintain()` tối đa reapply 1 lần rồi **back off vĩnh viễn** để tôn trọng `sys-clk`/HOS.
  2. **[bh3_unity_boot.c](file:///e:/!port/Honkai%20Impact%203rd/source/bh3_unity_boot.c), [hf_perf.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_perf.c), [main.c](file:///e:/!port/Honkai%20Impact%203rd/source/main.c):**
     - Gỡ toàn bộ gọi `nx_clocks_apply_game()` lặp trong watchdog, `frame_ms >= 200`, `frame_idx == 1` và quanh `preload_and_boot()`; chỉ set **1 lần duy nhất** sau màn splash.
  3. **[hf_imports.c](file:///e:/!port/Honkai%20Impact%203rd/source/hf_imports.c):**
     - Giãn chu kỳ Cooperative GC (`15s` bình thường / `5s` khi `mm_anon >= 800 MB` / `1.5s` sau defer) và thêm guard `if (gcp < 0x10000u) break;` khi duyệt `GC_threads[256]`.
  4. **Build `PGO=none`:** ngừng ghi `.gcda` định kỳ lên thẻ nhớ trong lúc kiểm chứng độ ổn định (dữ liệu 5 lần dump từ Test #24 đã có sẵn trong `pgo/` trên thẻ để build `PGO=use` sau).
- **Xác minh:** `batch_search` **0** `clkrstSetClockRate.*g_emc_sess`, **0** `appletSetCpuBoostMode`, **0** lời gọi `svcSetThreadActivity`, `Makefile:35` link thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++`, `backup/` nguyên vẹn.
- **Kết quả build trung gian (`PGO=none`):** `tools/build_switch.ps1 clean; tools/build_switch.ps1` **EXIT 0**, `2,164,454 B` (`2.06 MB`).

### Build #25 (`PGO=use`) — Nạp đủ 27/27 `.gcda` thật từ Test #24 (2027-01-01)
- **Nguồn profile:** 27 file `*.gcda` do người dùng copy từ Switch vào `switch/Honkai-Impact-3rd-nx/logs/*.gcda`, stage vào `.tmp/pgo/K~/.tmp/build-deko3d/` (đường dẫn mangled của GCC 16.1.0 trên Windows với `subst K:`).
- **Cấu hình `Makefile` line 45:** thêm `-Wno-error=coverage-mismatch` cạnh `-fprofile-use=../../.tmp/pgo -fprofile-correction -fbranch-probabilities -fvpt -funroll-loops -fpeel-loops -ftracer -DBH3_PGO_USE=1` (giữ thuần `-ldeko3d -lpng -lz -lnx -lm -lstdc++`, không link `-lgcov`).
- **Xác minh build & binary:**
  - `tools/build_switch.ps1 clean; tools/build_switch.ps1 PGO=use` **EXIT 0**.
  - **`MISSING_PROFILE=0`** (đã nạp đủ **27/27** file `.gcda`).
  - **22/22 file hot-path** (`dk_draw.c`, `dk_resources.c`, `dk_core.c`, `dk_shaders.c`, `dk_etc2.c`, `libc_shim.c`, `apkfs.c`, `android_ndk_shim.c`, `bh3_vloop.c`, `so_util.c`, ...) khớp 100% profile (`0` cảnh báo `coverage-mismatch`); chỉ 5 file vừa sửa clock/GC (`bh3_unity_boot.c`, `hf_imports.c`, `hf_perf.c`, `main.c`, `nx_clocks.c`) có cảnh báo `coverage-mismatch` (bỏ qua an toàn, không dừng build).
  - Binary NRO chứa `[pgo] PGO=use active`, **không** chứa `PGO=gen active`, **`GCDA_PATHS_IN_NRO=0`** (0 ghi `.gcda` lên thẻ SD khi chơi).
  - [Honkai-Impact-3rd-nx.nro](file:///e:/!port/Honkai%20Impact%203rd/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro): **`2,037,478 B` (`1.94 MB`, `2027-01-01 18:45:06`)** — gọn hơn cả `PGO=none` (`2.06 MB`) và `PGO=gen` (`2.67 MB`).

### GitHub Repo Documentation & Browser ZIP64 Web Installer (`docs/`) (2027-01-01)
- **Tài liệu theo mẫu `BanhMi93P/hyper-front-nx`:** [README.md](file:///e:/!port/Honkai%20Impact%203rd/README.md), [RELEASE_NOTES.md](file:///e:/!port/Honkai%20Impact%203rd/RELEASE_NOTES.md), [LICENSE](file:///e:/!port/Honkai%20Impact%203rd/LICENSE) (MIT, contributor `Bánh Mì (BanhMi93P)`), [config.txt.example](file:///e:/!port/Honkai%20Impact%203rd/config.txt.example), [.gitignore](file:///e:/!port/Honkai%20Impact%203rd/.gitignore) (chỉ cho phép `config.txt` + **7 file `server70/*.py` đã vá cho Switch**, chặn toàn bộ `.apk`/`.zip`/`.so`/`.dkpack`/`.nro`/`backup/`/`BM/`/`ryujinx/`/`.tmp/`).
- **Cập nhật [stage_sd.py](file:///e:/!port/Honkai%20Impact%203rd/tools/stage_sd.py):** mặc định `bh3_global_local_signed_1.0(1).apk` & `bh3-2023-resources(1).zip`, thêm `--apk`/`--resources`/`--out`, tự tạo **30 stub Wwise AKPK 60 byte** cho `*_CN*.pck` khi `--voice jp|none`.
- **GitHub Pages Web Installer (`docs/`):** [index.html](file:///e:/!port/Honkai%20Impact%203rd/docs/index.html), [app.js](file:///e:/!port/Honkai%20Impact%203rd/docs/app.js), [zip64.js](file:///e:/!port/Honkai%20Impact%203rd/docs/zip64.js), [style.css](file:///e:/!port/Honkai%20Impact%203rd/docs/style.css), `docs/icon.jpg` — song ngữ VI/EN, 100% client-side, streaming thẳng vào thẻ SD qua File System Access API + `StoredZipWriter` + fallback tải script Python offline.
- **Kiểm chứng Node.js (`v22.13.0`) trên file thật:**
  - `bh3_global_local_signed_1.0(1).apk` (`776.84 MB`): **`2,445` entries / `2.5 ms`**, `boot.config = "wait-for-native-debugger=0"`, `libil2cpp.so = 268,495,880 B`.
  - `bh3-2023-resources(1).zip` (`29.19 GB` ZIP64): **`2,388` entries / `3.4 ms`**, **`1,859` entry `>4 GB`**, last entry @ `31,338,072,372 B`, `Data/Verify.txt = 57,940 B` (`422` lines), sample `.usm` @ `26.55 GB` magic `43524944` (`CRID`).
  - `StoredZipWriter` PASS `zipfile.testzip() = None`; `node --check docs/app.js` & `py_compile tools/stage_sd.py` PASS.

### Web Installer — Bộ cài 1-click Windows `.bat` cho Firefox / Safari (2027-01-01)
- **Nguyên nhân lỗi trên Firefox:** Mozilla cố ý không hỗ trợ File System Access API (`window.showDirectoryPicker`); không dùng OPFS vì sẽ ghi ~29 GB vào profile Firefox trên ổ `C:`.
- **Giải pháp không cần Python (`docs/index.html`, `docs/style.css`, `docs/app.js`, `README.md`):**
  - Chuyển cảnh báo trên trình duyệt thiếu `showDirectoryPicker` thành khung thông tin xanh thân thiện (`#firefox-callout`), không bắt chọn 2 file 29 GB trên web, và ưu tiên nút chính **`install_bh3_nx.bat`**.
  - Polyglot `.bat` + PowerShell 5.1 `-STA` (pure ASCII, CRLF, không `EnableDelayedExpansion` nên đường dẫn có `!` như `E:\!port\` an toàn).
  - Auto-detect 2 file nguồn + optional Release ZIP cùng thư mục hoặc mở `OpenFileDialog` / `FolderBrowserDialog` (`TopMost`).
  - **Fix pitfall .NET Framework 4.8:** `[IO.Compression.CompressionLevel]::NoCompression` vẫn ghi `METHOD=8 (DEFLATE)` → tự viết `base.apk` thuần **`METHOD=0 (STORED)`** bằng `[IO.FileStream]` + `[IO.BinaryWriter]` (đọc `_crc32` / `Crc32` từ `ZipArchiveEntry`).
  - Ghi `Data/Verify.txt` dạng UTF-8 **không BOM** (LF), tạo stub Wwise AKPK 60 byte cho `*_CN*.pck`, overlay Release ZIP cuối cùng để giữ 7 file `server70/*.py` vá sẵn cho Switch.
- **Kiểm chứng smoke test thật (`.tmp/test_install_bh3_nx.bat` qua `cmd.exe /c`):**
  - `node --check docs/app.js` & `docs/zip64.js` PASS; `BAT_BYTES=25445`, `NON_ASCII=0`, `BARE_LF=0`, `PS_PARSE_ERRORS=0`.
  - **`ALL DONE in 8.3s`, `BAT_EXIT=0`:** `base.apk` **`1,480/1,480` entries, `NON_STORED=0`, `TESTZIP=None`** (`547.6 MB`); `LIBS_AND_LOOSE_OK=True`; `VERIFY_TXT_OK=True` (`44,047 B`, `BOM=False`); `CN_STUBS_OK=True` (`2` smoke stubs); **`ZIP64_TAIL_OK=True`** (`server-static/.../PatchConfig.xmf` @ **`31.34 GB`**, byte-exact); `RELEASE_OVERLAY_OK=True` (`12` files).

### Hotfix bộ cài — Thiếu giải nén `stdlib-arm64-v8a.imy` gây `Connection Failure` (`_sqlite3`) (2027-01-02)
- **Triệu chứng người dùng (`logs/server70.log`):** Unity hiện popup `Connection Failure`, log báo `ModuleNotFoundError: No module named '_sqlite3'`.
- **Nguyên nhân gốc:** `source/bh3_server70.c:43-64` nạp 21 module native Python 3.11 (`_sqlite3`, `_socket`, `_ssl`, `_json`, `_hashlib`, `select`, ...) từ `python/stdlib-native/arm64-v8a/*.cpython-311.so`, nhưng trong APK các `.so` này nằm lồng bên trong ZIP `assets/chaquopy/stdlib-arm64-v8a.imy` (`48` entries). Máy tác giả đã giải nén thủ công từ M4 nên chạy bình thường, còn cả 4 bộ cài (`docs/app.js` Browser / `.bat` / `.py`, `tools/stage_sd.py`) trước đó chỉ copy nguyên file `.imy` mà chưa bung ra `python/stdlib-native/arm64-v8a/`.
- **Đã sửa cả 4 đường cài + [README.md](file:///e:/!port/Honkai%20Impact%203rd/README.md):**
  - `docs/app.js` (Browser Web Installer): `readEntryBytes()` → `new Blob()` → `parseZip64()` bung toàn bộ `48` file `.so` vào `python/stdlib-native/arm64-v8a/`.
  - `docs/app.js` (1-click Windows `.bat`): `[IO.Compression.ZipFile]::OpenRead()` bung `python\stdlib-arm64-v8a.imy` → `python\stdlib-native\arm64-v8a\`.
  - `docs/app.js` (`.py` offline) & `tools/stage_sd.py`: `zipfile.ZipFile` bung ngay khi trích `stdlib-arm64-v8a.imy`.
- **Kiểm chứng:** `BROWSER_ZIP64_IMY_OK=True` (`48` entries, `21/21` required, `_sqlite3.cpython-311.so = 112,584 B`, magic `7f454c46`); `BAT_STDLIB_NATIVE_OK=True` (`TOTAL_SO=48`, `REQUIRED_VERIFIED=21/21` khớp kích thước & ELF magic); `node --check`, `PS_PARSE_ERRORS=0`, `py_compile` (`stage_sd.py` & `.py` sinh ra) đều PASS.

### Hotfix bộ cài #2 — Thiếu `libtersafe2.so` trong `KEEP_LIBS` (2027-01-02)
- **Triệu chứng người dùng (`logs/server70.log`, `570 B`):** bản vá `_sqlite3` đã hoạt động (`HTTP=127.0.0.1:8081`, `TCP=127.0.0.1:16100`, `GET /query_dispatch -> 200`, `GET /query_gateway -> 200`), nhưng game đứng sau `query_gateway` mà chưa gọi `DataVersion.unity3d`.
- **Nguyên nhân gốc:** Đối chiếu toàn bộ `36` `.so` trong APK với mọi chuỗi đường dẫn trong `source/` phát hiện đúng **1 file duy nhất còn thiếu** trong `KEEP_LIBS` là **`libtersafe2.so`** (`source/bh3_unity_boot.c:2876`, `source/so_util.c:897`). Thiếu file này khiến `MonoGameEntry.OnAcceptAgreement()` gọi `MonoMTP.TpInit()` → `Tp2Sdk.Tp2Ioctl()` ném `EntryPointNotFoundException` và dừng ở `Connecting to network...`.
- **Đã sửa:** thêm `libtersafe2.so` vào `KEEP_LIBS` trong [docs/app.js](file:///e:/!port/Honkai%20Impact%203rd/docs/app.js) (áp dụng đồng thời cho Web Installer, `.bat`, `.py`) và [tools/stage_sd.py](file:///e:/!port/Honkai%20Impact%203rd/tools/stage_sd.py); cập nhật `23 → 24` `.so` và Troubleshooting trong [README.md](file:///e:/!port/Honkai%20Impact%203rd/README.md).
