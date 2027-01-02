/* app.js -- Local browser ZIP64 installer for Honkai Impact 3rd v7.0 Switch port.
 * Author: Banh Mi (https://github.com/BanhMi93P)
 */
import {
  parseZip64,
  readEntryBytes,
  streamEntryToWritable,
  StoredZipWriter,
} from './zip64.js';

const KEEP_LIBS = new Set([
  'libanort.so',
  'libunity.so',
  'libil2cpp.so',
  'libmain.so',
  'libulua.so',
  'libAkSoundEngine.so',
  'libAkGuitarDistortion.so',
  'libAkHarmonizer.so',
  'libAkPitchShifter.so',
  'libAkRecorder.so',
  'libAkStereoDelay.so',
  'libAkTimeStretch.so',
  'libcri_ware_unity.so',
  'libcri_mana_vpx.so',
  'libassetnativeplugin.so',
  'libMHYComboCrypto.so',
  'libastrolabe-crypto.so',
  'libenet.so',
  'libpython3.11.so',
  'libsqlite3_python.so',
  'libssl_python.so',
  'libcrypto_python.so',
  'libkqpatch.so',
  'libtersafe2.so',
]);

// Valid 60-byte Wwise AKPK empty bank stub (suppresses HD audio download prompt)
const CN_AKPK_STUB = new Uint8Array([
  0x41,0x4b,0x50,0x4b,0x34,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x14,0x00,0x00,0x00,
  0x04,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x01,0x00,0x00,0x00,
  0x0c,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x73,0x66,0x78,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
]);

const I18N = {
  vi: {
    title: 'Honkai Impact 3rd v7.0 — Switch Web Installer',
    subtitle: 'Chuẩn bị file ra bất kỳ thư mục nào trên ổ cứng PC (nhanh hơn, rồi tự copy vào Switch) hoặc thẳng lên thẻ nhớ SD (100% xử lý cục bộ, không tải file lên máy chủ nào).',
    compatChecking: 'Đang kiểm tra hỗ trợ trình duyệt...',
    compatOk: 'Trình duyệt hỗ trợ ghi trực tiếp lên thẻ nhớ (File System Access API + ZIP64 Streaming).',
    compatNo: 'Chế độ Firefox / Safari: trình duyệt này chặn web ghi trực tiếp thư mục (showDirectoryPicker). Hãy dùng bộ cài 1-click Windows (.bat) bên dưới (không cần Python, tốc độ ổ cứng gốc), hoặc mở bằng Chrome / Edge / Brave nếu muốn cài trực tiếp trên web.',
    ffCalloutTitle: 'Đang dùng Firefox / Safari? Dùng bộ cài 1-click Windows (.bat)',
    ffCalloutBody: 'Firefox không cho phép web ghi trực tiếp vào thư mục (<code>showDirectoryPicker</code>). Hãy chọn tùy chọn dung lượng ở <strong>Bước 2</strong> bên dưới rồi tải file <code>install_bh3_nx.bat</code> — dùng sẵn PowerShell + .NET ZIP64 của Windows (<strong>không cần cài Python</strong>, hỗ trợ file 29.19 GB, chọn được bất kỳ ổ cứng PC hoặc thẻ nhớ SD). Người dùng macOS/Linux có thể tải script <code>.py</code>.',
    step1FfNote: 'Trên Firefox / Safari, bạn KHÔNG cần chọn 2 file 29 GB tại đây. Hãy chọn tùy chọn ở Bước 2 rồi tải file .bat — script sẽ tự nhận file nằm cùng thư mục hoặc mở cửa sổ chọn file của Windows.',
    step1Title: 'Chọn 2 file nguồn (+ gói Release tùy chọn)',
    apkHint: '~777 MB · APK Android arm64-v8a (Unity 2017.4.18f1 + server70)',
    resHint: '~29.19 GB · Gói ZIP64 tài nguyên đầy đủ v7.0 (KHÔNG giải nén tay)',
    relHint: 'Tải từ GitHub Releases — tự cài .nro, shaders.dkpack, config.txt & 7 file server70 vá sẵn cho Switch',
    optional: '(tùy chọn)',
    chooseFile: 'Chọn file',
    chooseFolder: 'Chọn thư mục',
    whereTitle: 'Tôi cần tìm đúng 2 file nào & lưu ý bản quyền?',
    whereBody:
      '<li><strong><code>bh3_global_local_signed_1.0(1).apk</code></strong> (~776.84 MB) — bản APK <code>arm64-v8a</code> Honkai Impact 3rd v7.0 Global Offline.</li>' +
      '<li><strong><code>bh3-2023-resources(1).zip</code></strong> (~29.19 GB) — gói ZIP64 tài nguyên đi kèm. <strong>Giữ nguyên file nén</strong>, không đổi tên và không giải nén trước.</li>' +
      '<li>Repo và trình cài này <strong>KHÔNG chứa hay cung cấp</strong> file game có bản quyền. Bạn phải tự dùng bản sao hợp pháp của mình.</li>',
    step2Title: 'Tùy chọn dung lượng thẻ nhớ',
    voiceLabel: 'Gói lồng tiếng (Audio .pck)',
    extraLabel: 'Video & Tiện ích',
    keepCgLabel: 'Giữ toàn bộ CG .usm (+6.24 GB)',
    resumeLabel: 'Bỏ qua file đã tồn tại & khớp dung lượng (Resume)',
    estLabel: 'Dung lượng ước tính trên thẻ nhớ:',
    step3Title: 'Chọn thư mục đích & Cài đặt',
    destTitle: 'Thư mục lưu đầu ra (bất kỳ thư mục nào trên PC, hoặc gốc thẻ SD sdmc:/)',
    destHint: 'Chưa chọn thư mục lưu — khuyên chọn ổ SSD/HDD trên PC cho nhanh rồi copy switch/Honkai-Impact-3rd-nx/ vào thẻ SD',
    btnStart: 'Bắt đầu cài đặt',
    btnCancel: 'Dừng lại',
    btnBatDl: 'Tải bộ cài 1-click Windows (.bat) — Không cần Python',
    btnPyDl: 'Tải script Python offline (.py)',
    doneTitle: 'Hoàn tất chuẩn bị file!',
    doneBody:
      'Nếu lưu trên ổ PC, hãy copy thư mục <code>switch/Honkai-Impact-3rd-nx/</code> vào <code>sdmc:/switch/</code> trên thẻ nhớ Switch. Nếu chưa chọn gói Release ở bước 1, hãy tải <code>Honkai-Impact-3rd-nx-v1.0.zip</code> từ GitHub Releases và giải nén ghi đè vào <code>sdmc:/</code>. Khi mở game trên Switch, giữ <strong>R</strong> khi mở một game bất kỳ để vào <code>hbmenu</code> chế độ <strong>Full RAM</strong> (không chạy ở Applet Mode).',
    footerNote: '100% client-side · Không thu thập dữ liệu · Không phân phối tài sản bản quyền.',
  },
  en: {
    title: 'Honkai Impact 3rd v7.0 — Switch Web Installer',
    subtitle: 'Prepare Nintendo Switch files to any folder on your PC (faster, then copy to SD) or directly onto your SD card (100% local streaming — zero uploads).',
    compatChecking: 'Checking browser support...',
    compatOk: 'Your browser supports direct SD card writing (File System Access API + ZIP64 Streaming).',
    compatNo: 'Firefox / Safari mode: this browser intentionally blocks direct folder writes (showDirectoryPicker). Use the 1-click Windows installer (.bat) below (no Python required, native SSD speed), or open this page in Chrome / Edge / Brave for direct in-browser writing.',
    ffCalloutTitle: 'Using Firefox / Safari? Download the 1-Click Windows Installer (.bat)',
    ffCalloutBody: 'Firefox blocks websites from writing directly to folders (<code>showDirectoryPicker</code>). Pick your storage options in <strong>Step 2</strong> below and download <code>install_bh3_nx.bat</code> — powered by built-in Windows PowerShell + .NET ZIP64 (<strong>no Python required</strong>, streams the 29.19 GB archive at native disk speed to any PC folder or Switch SD card). macOS/Linux users can download the <code>.py</code> script.',
    step1FfNote: 'On Firefox / Safari you do NOT need to pick the 29 GB files here. Just configure Step 2 and download the .bat — it auto-detects files in the same folder or opens native Windows file pickers.',
    step1Title: 'Select the 2 source files (+ optional Release ZIP)',
    apkHint: '~777 MB · Android arm64-v8a APK (Unity 2017.4.18f1 + server70)',
    resHint: '~29.19 GB · Full v7.0 resources ZIP64 archive (do NOT extract manually)',
    relHint: 'From GitHub Releases — overlays .nro, shaders.dkpack, config.txt & the 7 Switch-patched server70 scripts',
    optional: '(optional)',
    chooseFile: 'Choose File',
    chooseFolder: 'Choose Folder',
    whereTitle: 'Which 2 exact files do I need & copyright notice?',
    whereBody:
      '<li><strong><code>bh3_global_local_signed_1.0(1).apk</code></strong> (~776.84 MB) — Honkai Impact 3rd v7.0 Global Offline <code>arm64-v8a</code> APK.</li>' +
      '<li><strong><code>bh3-2023-resources(1).zip</code></strong> (~29.19 GB) — matching v7.0 resources ZIP64 archive. <strong>Keep it zipped</strong> — do not rename or pre-extract.</li>' +
      '<li>This repository and installer contain <strong>NO</strong> copyrighted game files. Supply your own legally obtained copy.</li>',
    step2Title: 'SD Card Size Options',
    voiceLabel: 'Voice Packs (Audio .pck)',
    extraLabel: 'Videos & Resume',
    keepCgLabel: 'Keep all CG .usm videos (+6.24 GB)',
    resumeLabel: 'Skip existing files with matching size (Resume)',
    estLabel: 'Estimated SD card usage:',
    step3Title: 'Select Destination & Install',
    destTitle: 'Output folder (any folder on your PC drive, or Switch SD card root sdmc:/)',
    destHint: 'No output folder selected — saving to a PC SSD/HDD first and copying switch/Honkai-Impact-3rd-nx/ to SD is faster',
    btnStart: 'Start Install',
    btnCancel: 'Cancel',
    btnBatDl: 'Download 1-Click Windows Installer (.bat) — No Python Needed',
    btnPyDl: 'Download Offline Python Script (.py)',
    doneTitle: 'File preparation complete!',
    doneBody:
      'If you saved to a PC folder, copy <code>switch/Honkai-Impact-3rd-nx/</code> to <code>sdmc:/switch/</code> on your Switch SD card. If you did not select the Release ZIP in Step 1, extract <code>Honkai-Impact-3rd-nx-v1.0.zip</code> from GitHub Releases directly to <code>sdmc:/</code> (overwrite). On Switch, hold <strong>R</strong> while launching any title to open <code>hbmenu</code> in <strong>Full RAM mode</strong> (Applet Mode is not supported).',
    footerNote: '100% client-side · No telemetry · No copyrighted game assets distributed.',
  },
};

let curLang = 'vi';
const state = {
  apkFile: null,
  apkZip: null,
  resFile: null,
  resZip: null,
  relFile: null,
  relZip: null,
  destRoot: null,
  destAppDir: null,
  running: false,
  abortCtrl: null,
};

const $ = (id) => document.getElementById(id);

function applyLang(lang) {
  curLang = lang;
  const dict = I18N[lang];
  document.documentElement.lang = lang;
  $('btn-lang-vi').classList.toggle('active', lang === 'vi');
  $('btn-lang-en').classList.toggle('active', lang === 'en');
  document.querySelectorAll('[data-i18n]').forEach((el) => {
    const k = el.getAttribute('data-i18n');
    if (dict[k]) el.textContent = dict[k];
  });
  document.querySelectorAll('[data-i18n-html]').forEach((el) => {
    const k = el.getAttribute('data-i18n-html');
    if (dict[k]) el.innerHTML = dict[k];
  });
  updateCompatBanner();
}

function log(msg, cls = '') {
  const box = $('log-box');
  const line = document.createElement('div');
  if (cls) line.className = cls;
  const ts = new Date().toLocaleTimeString();
  line.textContent = `[${ts}] ${msg}`;
  box.appendChild(line);
  box.scrollTop = box.scrollHeight;
}

function fmtBytes(b) {
  if (b >= 1073741824) return `${(b / 1073741824).toFixed(2)} GB`;
  if (b >= 1048576) return `${(b / 1048576).toFixed(1)} MB`;
  if (b >= 1024) return `${(b / 1024).toFixed(1)} KB`;
  return `${b} B`;
}

function updateCompatBanner() {
  const hasFS = typeof window.showDirectoryPicker === 'function';
  const hasDS = typeof DecompressionStream !== 'undefined';
  const directOk = hasFS && hasDS;
  const el = $('compat-banner');
  const ffCallout = $('firefox-callout');
  const ffNote = $('step1-ff-note');
  const btnStart = $('btn-start');
  const btnBat = $('btn-bat-dl');

  if (directOk) {
    el.className = 'banner ok';
    el.textContent = I18N[curLang].compatOk;
    if (ffCallout) ffCallout.style.display = 'none';
    if (ffNote) ffNote.style.display = 'none';
    document.body.classList.remove('browser-no-fs');
    if (btnStart) btnStart.className = 'btn primary';
    if (btnBat) btnBat.className = 'btn gold';
  } else {
    el.className = 'banner info';
    el.textContent = I18N[curLang].compatNo;
    if (ffCallout) ffCallout.style.display = 'flex';
    if (ffNote) ffNote.style.display = 'block';
    document.body.classList.add('browser-no-fs');
    if (btnStart) btnStart.className = 'btn';
    if (btnBat) btnBat.className = 'btn primary';
  }
}

function wantResource(name, voice, keepCg) {
  if (name.startsWith('assets/Video/') && name.toLowerCase().endsWith('.usm')) {
    if (name.includes('/PV_7.0_')) return true;
    return keepCg;
  }
  if (name.startsWith('assets/Audio/') && name.toLowerCase().endsWith('.pck')) {
    const bn = name.split('/').pop();
    const isJp = bn.includes('_JP_') || bn.includes('_JP.');
    const isCn = bn.includes('_CN_') || bn.includes('_CN.');
    if (isJp) return voice === 'jp' || voice === 'all';
    if (isCn) return voice === 'cn' || voice === 'all';
    return true;
  }
  return true;
}

function isCnPck(name) {
  const bn = name.split('/').pop();
  return name.startsWith('assets/Audio/') && bn.toLowerCase().endsWith('.pck') && (bn.includes('_CN_') || bn.includes('_CN.'));
}

function updateEstimate() {
  const voice = $('opt-voice').value;
  const keepCg = $('opt-keep-cg').checked;
  let bytes = 0;

  if (state.apkZip) {
    for (const e of state.apkZip.entries) {
      if (e.name.endsWith('/')) continue;
      if (e.name.startsWith('lib/arm64-v8a/')) {
        if (KEEP_LIBS.has(e.name.split('/').pop())) bytes += e.uncompSize;
      } else if (e.name.startsWith('assets/server70/') || e.name.startsWith('assets/chaquopy/')) {
        bytes += e.uncompSize;
      } else if (e.name.startsWith('assets/') && !e.name.startsWith('assets/Video/')) {
        bytes += e.uncompSize;
      }
    }
    bytes += 61 * 1024 * 1024; // loose global-metadata.dat
  } else {
    bytes += 1.07 * 1073741824;
  }

  if (state.resZip) {
    for (const e of state.resZip.entries) {
      if (e.name.endsWith('/')) continue;
      if (wantResource(e.name, voice, keepCg)) bytes += e.uncompSize;
    }
  } else {
    let resGb = 29.19;
    if (!keepCg) resGb -= 6.24;
    if (voice === 'jp') resGb -= 3.62;
    else if (voice === 'cn') resGb -= 3.87;
    else if (voice === 'none') resGb -= 7.49;
    bytes += resGb * 1073741824;
  }

  if (state.relZip) {
    for (const e of state.relZip.entries) {
      if (!e.name.endsWith('/')) bytes += e.uncompSize;
    }
  }

  $('est-size').textContent = `~${(bytes / 1073741824).toFixed(2)} GB`;
  updateStartReady();
}

function updateStartReady() {
  const ok = !state.running && !!state.apkZip && !!state.resZip && !!state.destAppDir;
  $('btn-start').disabled = !ok;
  $('btn-cancel').disabled = !state.running;
}

async function onPickApk(ev) {
  const f = ev.target.files[0];
  if (!f) return;
  try {
    log(`Parsing APK: ${f.name} (${fmtBytes(f.size)})...`);
    const z = await parseZip64(f);
    const hasIl2 = z.entries.some((e) => e.name === 'lib/arm64-v8a/libil2cpp.so');
    const hasUni = z.entries.some((e) => e.name === 'lib/arm64-v8a/libunity.so');
    const hasSrv = z.entries.some((e) => e.name.startsWith('assets/server70/'));
    if (!hasIl2 || !hasUni || !hasSrv) {
      throw new Error('Missing libil2cpp.so / libunity.so / server70 inside APK (wrong version or 32-bit APK).');
    }
    state.apkFile = f;
    state.apkZip = z;
    $('slot-apk').className = 'file-slot ready';
    $('status-apk').className = 'file-status ok';
    $('status-apk').textContent = `OK · ${f.name} · ${fmtBytes(f.size)} · ${z.entryCount} entries`;
    log(`APK OK: ${z.entryCount} entries verified.`, 'ok');
    updateEstimate();
  } catch (err) {
    state.apkFile = null;
    state.apkZip = null;
    $('slot-apk').className = 'file-slot error';
    $('status-apk').className = 'file-status err';
    $('status-apk').textContent = `Error: ${err.message}`;
    log(`APK error: ${err.message}`, 'err');
    updateStartReady();
  }
}

async function onPickRes(ev) {
  const f = ev.target.files[0];
  if (!f) return;
  try {
    log(`Parsing resources ZIP64: ${f.name} (${fmtBytes(f.size)})...`);
    const z = await parseZip64(f);
    const hasXmf = z.entries.some((e) => e.name === 'StreamingAsb/android/Blocks_7_0.xmf');
    const hasVer = z.entries.some((e) => e.name === 'Data/Verify.txt');
    if (!hasXmf || !hasVer) {
      throw new Error('Missing StreamingAsb/android/Blocks_7_0.xmf or Data/Verify.txt.');
    }
    state.resFile = f;
    state.resZip = z;
    $('slot-res').className = 'file-slot ready';
    $('status-res').className = 'file-status ok';
    $('status-res').textContent = `OK (${z.isZip64 ? 'ZIP64' : 'ZIP'}) · ${f.name} · ${fmtBytes(f.size)} · ${z.entryCount} entries`;
    log(`Resources ZIP OK (${z.isZip64 ? 'ZIP64' : 'ZIP'}): ${z.entryCount} entries verified.`, 'ok');
    updateEstimate();
  } catch (err) {
    state.resFile = null;
    state.resZip = null;
    $('slot-res').className = 'file-slot error';
    $('status-res').className = 'file-status err';
    $('status-res').textContent = `Error: ${err.message}`;
    log(`Resources ZIP error: ${err.message}`, 'err');
    updateStartReady();
  }
}

async function onPickRel(ev) {
  const f = ev.target.files[0];
  if (!f) return;
  try {
    log(`Parsing Release ZIP: ${f.name} (${fmtBytes(f.size)})...`);
    const z = await parseZip64(f);
    state.relFile = f;
    state.relZip = z;
    $('slot-rel').className = 'file-slot ready';
    $('status-rel').className = 'file-status ok';
    $('status-rel').textContent = `OK · ${f.name} · ${fmtBytes(f.size)} · ${z.entryCount} entries`;
    log(`Release ZIP loaded: ${z.entryCount} entries.`, 'ok');
    updateEstimate();
  } catch (err) {
    state.relFile = null;
    state.relZip = null;
    $('slot-rel').className = 'file-slot error';
    $('status-rel').className = 'file-status err';
    $('status-rel').textContent = `Error: ${err.message}`;
    log(`Release ZIP error: ${err.message}`, 'err');
  }
}

async function onPickDest() {
  if (typeof window.showDirectoryPicker !== 'function') {
    alert(I18N[curLang].compatNo);
    return;
  }
  try {
    const dir = await window.showDirectoryPicker({ mode: 'readwrite' });
    state.destRoot = dir;
    if (dir.name === 'Honkai-Impact-3rd-nx') {
      state.destAppDir = dir;
      $('status-dest').textContent = `OK · ${dir.name}/`;
    } else if (dir.name.toLowerCase() === 'switch') {
      state.destAppDir = await dir.getDirectoryHandle('Honkai-Impact-3rd-nx', { create: true });
      $('status-dest').textContent = `OK · ${dir.name}/Honkai-Impact-3rd-nx/`;
    } else {
      const sw = await dir.getDirectoryHandle('switch', { create: true });
      state.destAppDir = await sw.getDirectoryHandle('Honkai-Impact-3rd-nx', { create: true });
      $('status-dest').textContent = `OK · ${dir.name}/switch/Honkai-Impact-3rd-nx/`;
    }
    $('slot-dest').className = 'file-slot ready';
    $('status-dest').className = 'file-status ok';
    log(`Destination set: ${$('status-dest').textContent}`, 'ok');
    updateStartReady();
  } catch (err) {
    if (err.name !== 'AbortError') {
      log(`Folder error: ${err.message}`, 'err');
    }
  }
}

const dirCache = new WeakMap();
async function getDirForPath(baseDir, relPath) {
  const parts = relPath.split('/').filter(Boolean);
  parts.pop(); // remove filename
  let cur = baseDir;
  for (const seg of parts) {
    let map = dirCache.get(cur);
    if (!map) {
      map = new Map();
      dirCache.set(cur, map);
    }
    if (!map.has(seg)) {
      map.set(seg, await cur.getDirectoryHandle(seg, { create: true }));
    }
    cur = map.get(seg);
  }
  return cur;
}

async function fileMatchesSize(parentDir, fileName, expectedSize) {
  try {
    const fh = await parentDir.getFileHandle(fileName, { create: false });
    const f = await fh.getFile();
    return f.size === expectedSize;
  } catch {
    return false;
  }
}

async function writeRawFile(baseDir, relPath, u8) {
  const parent = await getDirForPath(baseDir, relPath);
  const name = relPath.split('/').pop();
  const fh = await parent.getFileHandle(name, { create: true });
  const w = await fh.createWritable();
  await w.write(u8);
  await w.close();
}

async function startInstall() {
  if (!state.apkZip || !state.resZip || !state.destAppDir) return;
  state.running = true;
  state.abortCtrl = new AbortController();
  const signal = state.abortCtrl.signal;
  $('done-card').style.display = 'none';
  updateStartReady();

  const voice = $('opt-voice').value;
  const keepCg = $('opt-keep-cg').checked;
  const resume = $('opt-resume').checked;
  const appDir = state.destAppDir;

  // Build exact task plan for progress bars
  const apkLibs = [];
  const apkSrv = [];
  const apkPy = [];
  const apkAssets = [];
  for (const e of state.apkZip.entries) {
    if (e.name.endsWith('/')) continue;
    if (e.name.startsWith('lib/arm64-v8a/')) {
      if (KEEP_LIBS.has(e.name.split('/').pop())) apkLibs.push(e);
    } else if (e.name.startsWith('assets/server70/')) {
      apkSrv.push(e);
    } else if (e.name.startsWith('assets/chaquopy/')) {
      apkPy.push(e);
    } else if (e.name.startsWith('assets/') && !e.name.startsWith('assets/Video/')) {
      apkAssets.push(e);
    }
  }

  const resKeep = [];
  const cnStubs = [];
  for (const e of state.resZip.entries) {
    if (e.name.endsWith('/')) continue;
    if (wantResource(e.name, voice, keepCg)) {
      resKeep.push(e);
    } else if (isCnPck(e.name) && (voice === 'jp' || voice === 'none')) {
      cnStubs.push(e);
    }
  }

  const relEntries = state.relZip
    ? state.relZip.entries.filter((e) => !e.name.endsWith('/'))
    : [];

  const totalFiles = apkLibs.length + apkSrv.length + apkPy.length + 1 + resKeep.length + cnStubs.length + relEntries.length;
  let totalBytes = 0;
  for (const arr of [apkLibs, apkSrv, apkPy, apkAssets, resKeep, relEntries]) {
    for (const e of arr) totalBytes += e.uncompSize;
  }

  let doneFiles = 0;
  let doneBytes = 0;
  const tStart = performance.now();

  const updateProg = () => {
    const pct = totalBytes > 0 ? Math.min(100, (doneBytes / totalBytes) * 100) : 0;
    const elapsedSec = Math.max(0.001, (performance.now() - tStart) / 1000);
    const speedMb = (doneBytes / 1048576) / elapsedSec;
    $('prog-fill').style.width = `${pct.toFixed(1)}%`;
    $('prog-pct').textContent = `${pct.toFixed(1)}%`;
    $('prog-files').textContent = `${doneFiles} / ${totalFiles} files`;
    $('prog-bytes').textContent = `${(doneBytes / 1073741824).toFixed(2)} / ${(totalBytes / 1073741824).toFixed(2)} GB`;
    $('prog-speed').textContent = `${speedMb.toFixed(1)} MB/s`;
  };

  try {
    // Ensure base dirs exist
    for (const d of ['save', 'cache', 'logs', 'logs/shaders', 'logs/dumped_shaders', 'lib', 'server70', 'python', 'files', 'resources']) {
      await getDirForPath(appDir, `${d}/.keep`);
    }

    const extractList = async (srcFile, list, mapDest) => {
      for (const e of list) {
        if (signal.aborted) throw new DOMException('Cancelled', 'AbortError');
        const destRel = mapDest(e.name);
        if (!destRel) {
          doneFiles++;
          doneBytes += e.uncompSize;
          continue;
        }
        const parent = await getDirForPath(appDir, destRel);
        const fname = destRel.split('/').pop();
        if (resume && await fileMatchesSize(parent, fname, e.uncompSize)) {
          doneFiles++;
          doneBytes += e.uncompSize;
          updateProg();
          continue;
        }
        const fh = await parent.getFileHandle(fname, { create: true });
        const w = await fh.createWritable();
        await streamEntryToWritable(srcFile, e, w, {
          signal,
          onProgress: (delta) => {
            doneBytes += delta;
            updateProg();
          },
        });
        await w.close();
        doneFiles++;
        updateProg();
      }
    };

    log(`[1/5] Extracting ${apkLibs.length} arm64-v8a libraries...`);
    await extractList(state.apkFile, apkLibs, (n) => `lib/${n.split('/').pop()}`);

    log(`[2/5] Extracting ${apkSrv.length} server70 + ${apkPy.length} Python 3.11 files...`);
    await extractList(state.apkFile, apkSrv, (n) => `server70/${n.slice('assets/server70/'.length)}`);
    await extractList(state.apkFile, apkPy, (n) => `python/${n.slice('assets/chaquopy/'.length)}`);

    // Unpack native Python stdlib extensions (including _sqlite3, _socket, _ssl) from stdlib-arm64-v8a.imy
    const stdlibImyEntry = apkPy.find((e) => e.name === 'assets/chaquopy/stdlib-arm64-v8a.imy');
    if (stdlibImyEntry) {
      const imyBytes = await readEntryBytes(state.apkFile, stdlibImyEntry);
      const imyBlob = new Blob([imyBytes]);
      const imyZip = await parseZip64(imyBlob);
      let unpackedCnt = 0;
      for (const sub of imyZip.entries) {
        if (signal.aborted) throw new DOMException('Cancelled', 'AbortError');
        if (sub.name.endsWith('/')) continue;
        const destRel = `python/stdlib-native/arm64-v8a/${sub.name}`;
        const parent = await getDirForPath(appDir, destRel);
        const fname = destRel.split('/').pop();
        if (resume && await fileMatchesSize(parent, fname, sub.uncompSize)) {
          unpackedCnt++;
          continue;
        }
        const raw = await readEntryBytes(imyBlob, sub);
        await writeRawFile(appDir, destRel, raw);
        unpackedCnt++;
      }
      log(`Unpacked ${unpackedCnt} native Python stdlib modules -> python/stdlib-native/arm64-v8a/.`, 'ok');
    }

    log(`[3/5] Building pure-STORED base.apk (${apkAssets.length} assets)...`);
    const baseFh = await appDir.getFileHandle('base.apk', { create: true });
    const baseWriter = await baseFh.createWritable();
    const zWriter = new StoredZipWriter(baseWriter);
    for (const e of apkAssets) {
      if (signal.aborted) throw new DOMException('Cancelled', 'AbortError');
      const data = await readEntryBytes(state.apkFile, e);
      await zWriter.addEntry(e.name, data);
      if (e.name === 'assets/bin/Data/boot.config' || e.name === 'assets/bin/Data/Managed/Metadata/global-metadata.dat') {
        await writeRawFile(appDir, e.name, data);
      }
      doneBytes += data.byteLength;
      updateProg();
    }
    await zWriter.finish();
    doneFiles++;
    log('base.apk built cleanly (pure STORED).', 'ok');

    log(`[4/5] Streaming ${resKeep.length} resource files from ZIP64...`);
    for (const e of resKeep) {
      if (signal.aborted) throw new DOMException('Cancelled', 'AbortError');
      const isVerify = e.name === 'Data/Verify.txt';
      const toFiles =
        e.name.startsWith('Data/data/') ||
        e.name.startsWith('StreamingAsb/') ||
        e.name.startsWith('assets/Video/') ||
        e.name.startsWith('assets/Audio/') ||
        isVerify;
      const destRel = toFiles ? `files/${e.name}` : `resources/${e.name}`;

      if (isVerify) {
        const raw = await readEntryBytes(state.resFile, e);
        const txt = new TextDecoder('utf-8').decode(raw)
          .replace(/\r\n/g, '\n').replace(/\r/g, '\n')
          .replaceAll('/storage/emulated/0/Android/data/com.miHoYo.enterprise.NGHSoD/files/', '/switch/Honkai-Impact-3rd-nx/files/');
        await writeRawFile(appDir, destRel, new TextEncoder().encode(txt));
        doneFiles++;
        doneBytes += e.uncompSize;
        updateProg();
        continue;
      }

      const parent = await getDirForPath(appDir, destRel);
      const fname = destRel.split('/').pop();
      if (resume && await fileMatchesSize(parent, fname, e.uncompSize)) {
        doneFiles++;
        doneBytes += e.uncompSize;
        updateProg();
        continue;
      }
      const fh = await parent.getFileHandle(fname, { create: true });
      const w = await fh.createWritable();
      await streamEntryToWritable(state.resFile, e, w, {
        signal,
        onProgress: (delta) => {
          doneBytes += delta;
          updateProg();
        },
      });
      await w.close();
      doneFiles++;
      if ((doneFiles % 100) === 0) {
        log(`Progress: ${doneFiles}/${totalFiles} files (${(doneBytes / 1073741824).toFixed(2)} GB)`);
      }
      updateProg();
    }

    if (cnStubs.length > 0) {
      log(`Writing ${cnStubs.length} Wwise AKPK stubs (60 B each) for skipped CN voices...`);
      for (const e of cnStubs) {
        if (signal.aborted) throw new DOMException('Cancelled', 'AbortError');
        await writeRawFile(appDir, `files/${e.name}`, CN_AKPK_STUB);
        doneFiles++;
        updateProg();
      }
    }

    if (relEntries.length > 0) {
      log(`[5/5] Overlaying ${relEntries.length} Release files (.nro, shaders.dkpack, patched server70)...`);
      await extractList(state.relFile, relEntries, (n) => {
        const prefix = 'switch/Honkai-Impact-3rd-nx/';
        const idx = n.indexOf(prefix);
        if (idx >= 0) return n.slice(idx + prefix.length);
        return n;
      });
    } else {
      log('[5/5] No Release ZIP selected — remember to extract Honkai-Impact-3rd-nx-v1.0.zip to sdmc:/!', 'warn');
    }

    updateProg();
    log('ALL DONE! SD card is ready for Nintendo Switch.', 'ok');
    $('done-card').style.display = 'block';
  } catch (err) {
    if (err.name === 'AbortError') {
      log('Installation cancelled by user (you can re-run with Resume ON).', 'warn');
    } else {
      log(`INSTALL ERROR: ${err.message}`, 'err');
      console.error(err);
    }
  } finally {
    state.running = false;
    state.abortCtrl = null;
    updateStartReady();
  }
}

function buildWindowsBatInstaller({ voice, keepCg, resume }) {
  const keepLibsPs = Array.from(KEEP_LIBS).map((x) => `'${x}'`).join(',');
  const psBool = (v) => (v ? '$true' : '$false');
  const script = `<# :
@echo off
setlocal
title Honkai Impact 3rd v7.0 - Switch Installer (BanhMi93P)
set "BH3_BAT=%~f0"
powershell -NoProfile -STA -ExecutionPolicy Bypass -Command "$c=[IO.File]::ReadAllText($env:BH3_BAT,[Text.Encoding]::UTF8); Invoke-Expression $c"
set "EC=%ERRORLEVEL%"
echo.
if not "%BH3_NO_PAUSE%"=="1" pause
exit /b %EC%
#>
$ErrorActionPreference = 'Stop'

# Options baked from Web Installer Step 2
$Voice = '${voice}'
$KeepCg = ${psBool(keepCg)}
$Resume = ${psBool(resume)}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.Windows.Forms

$scriptDir = if ($env:BH3_BAT) { [IO.Path]::GetDirectoryName($env:BH3_BAT) } else { (Get-Location).Path }
$smokeMax = 0
if ($env:BH3_SMOKE_MAX) { [void][int]::TryParse($env:BH3_SMOKE_MAX, [ref]$smokeMax) }

$KeepLibs = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
foreach ($lib in @(${keepLibsPs})) { [void]$KeepLibs.Add($lib) }

$CnStubHex = '414b504b340000000100000014000000040000000400000004000000010000000c000000000000007366780000000000000000000000000000000000'
$CnStubBytes = New-Object byte[] ($CnStubHex.Length / 2)
for ($i = 0; $i -lt $CnStubBytes.Length; $i++) {
    $CnStubBytes[$i] = [Convert]::ToByte($CnStubHex.Substring($i * 2, 2), 16)
}

$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$VerifyOld = '/storage/emulated/0/Android/data/com.miHoYo.enterprise.NGHSoD/files/'
$VerifyNew = '/switch/Honkai-Impact-3rd-nx/files/'

function New-TopOwner {
    $f = New-Object System.Windows.Forms.Form
    $f.TopMost = $true
    $f.StartPosition = 'CenterScreen'
    $f.Width = 1
    $f.Height = 1
    $f.ShowInTaskbar = $false
    return $f
}

function Pick-File([string]$title, [string]$filter, [string]$initialDir) {
    $owner = New-TopOwner
    try {
        $dlg = New-Object System.Windows.Forms.OpenFileDialog
        $dlg.Title = $title
        $dlg.Filter = $filter
        $dlg.CheckFileExists = $true
        if ($initialDir -and (Test-Path -LiteralPath $initialDir)) {
            $dlg.InitialDirectory = $initialDir
        }
        $res = $dlg.ShowDialog($owner)
        if ($res -eq [System.Windows.Forms.DialogResult]::OK) { return $dlg.FileName }
        return $null
    } finally {
        $owner.Dispose()
    }
}

function Pick-Folder([string]$desc, [string]$initialDir) {
    $owner = New-TopOwner
    try {
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = $desc
        $dlg.ShowNewFolderButton = $true
        if ($initialDir -and (Test-Path -LiteralPath $initialDir)) {
            $dlg.SelectedPath = $initialDir
        }
        $res = $dlg.ShowDialog($owner)
        if ($res -eq [System.Windows.Forms.DialogResult]::OK) { return $dlg.SelectedPath }
        return $null
    } finally {
        $owner.Dispose()
    }
}

function Normalize-OutApp([string]$chosen) {
    $clean = $chosen.TrimEnd('\\', '/')
    $leaf = [IO.Path]::GetFileName($clean)
    if ($leaf -eq 'Honkai-Impact-3rd-nx') { return $clean }
    if ($leaf.ToLowerInvariant() -eq 'switch') { return [IO.Path]::Combine($clean, 'Honkai-Impact-3rd-nx') }
    return [IO.Path]::Combine($clean, 'switch\\Honkai-Impact-3rd-nx')
}

function Want-Resource([string]$name) {
    $lower = $name.ToLowerInvariant()
    if ($name.StartsWith('assets/Video/') -and $lower.EndsWith('.usm')) {
        if ($name.Contains('/PV_7.0_')) { return $true }
        return $KeepCg
    }
    if ($name.StartsWith('assets/Audio/') -and $lower.EndsWith('.pck')) {
        $bn = $name.Substring($name.LastIndexOf('/') + 1)
        $isJp = $bn.Contains('_JP_') -or $bn.Contains('_JP.')
        $isCn = $bn.Contains('_CN_') -or $bn.Contains('_CN.')
        if ($isJp) { return ($Voice -eq 'jp' -or $Voice -eq 'all') }
        if ($isCn) { return ($Voice -eq 'cn' -or $Voice -eq 'all') }
        return $true
    }
    return $true
}

function Is-CnPck([string]$name) {
    $bn = $name.Substring($name.LastIndexOf('/') + 1)
    return $name.StartsWith('assets/Audio/') -and $bn.ToLowerInvariant().EndsWith('.pck') -and ($bn.Contains('_CN_') -or $bn.Contains('_CN.'))
}

function Get-EntryCrc32([System.IO.Compression.ZipArchiveEntry]$entry) {
    $prop = $entry.GetType().GetProperty('Crc32')
    if ($prop) { return [uint32]$prop.GetValue($entry, $null) }
    $fld = $entry.GetType().GetField('_crc32', [Reflection.BindingFlags]'NonPublic,Instance')
    if ($fld) { return [uint32]$fld.GetValue($entry) }
    throw "Cannot read CRC32 from ZipArchiveEntry for $($entry.FullName)"
}

function Copy-StreamWithBuf([IO.Stream]$src, [IO.Stream]$dst, [byte[]]$buf) {
    while ($true) {
        $n = $src.Read($buf, 0, $buf.Length)
        if ($n -le 0) { break }
        $dst.Write($buf, 0, $n)
    }
}

function Ensure-ParentDir([string]$filePath) {
    $dir = [IO.Path]::GetDirectoryName($filePath)
    if ($dir -and -not [IO.Directory]::Exists($dir)) {
        [void][IO.Directory]::CreateDirectory($dir)
    }
}

function Fmt-Bytes([double]$b) {
    if ($b -ge 1073741824) { return ('{0:N2} GB' -f ($b / 1073741824.0)) }
    if ($b -ge 1048576) { return ('{0:N1} MB' -f ($b / 1048576.0)) }
    if ($b -ge 1024) { return ('{0:N1} KB' -f ($b / 1024.0)) }
    return ('{0:N0} B' -f $b)
}

Write-Host '================================================================' -ForegroundColor Cyan
Write-Host '  Honkai Impact 3rd v7.0 - Switch 1-Click Windows Installer' -ForegroundColor Cyan
Write-Host '  Built-in PowerShell + .NET ZIP64 (No Python Required)' -ForegroundColor DarkCyan
Write-Host "  Options: voice=$Voice | keep_cg=$KeepCg | resume=$Resume" -ForegroundColor DarkCyan
Write-Host '================================================================' -ForegroundColor Cyan
Write-Host ''

# 1. Resolve APK
$apkPath = $env:BH3_APK
if (-not $apkPath) {
    $cand = [IO.Path]::Combine($scriptDir, 'bh3_global_local_signed_1.0(1).apk')
    if (Test-Path -LiteralPath $cand) { $apkPath = $cand }
}
if (-not $apkPath -or -not (Test-Path -LiteralPath $apkPath)) {
    Write-Host 'Select bh3_global_local_signed_1.0(1).apk...'
    $apkPath = Pick-File 'Select bh3_global_local_signed_1.0(1).apk' 'APK files (*.apk;*.zip)|*.apk;*.zip|All files (*.*)|*.*' $scriptDir
    if (-not $apkPath) { Write-Host 'Cancelled (no APK selected).' -ForegroundColor Yellow; exit 1 }
}

# 2. Resolve resources ZIP64
$resPath = $env:BH3_RES
if (-not $resPath) {
    $cand = [IO.Path]::Combine($scriptDir, 'bh3-2023-resources(1).zip')
    if (Test-Path -LiteralPath $cand) { $resPath = $cand }
}
if (-not $resPath -or -not (Test-Path -LiteralPath $resPath)) {
    Write-Host 'Select bh3-2023-resources(1).zip (~29.19 GB)...'
    $resPath = Pick-File 'Select bh3-2023-resources(1).zip' 'ZIP archives (*.zip)|*.zip|All files (*.*)|*.*' $scriptDir
    if (-not $resPath) { Write-Host 'Cancelled (no resources ZIP selected).' -ForegroundColor Yellow; exit 1 }
}

# 3. Resolve optional Release ZIP
$relPath = $env:BH3_REL
if (-not $relPath -and -not $env:BH3_OUT) {
    $relHit = Get-ChildItem -LiteralPath $scriptDir -Filter 'Honkai-Impact-3rd-nx-*.zip' -File -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($relHit) {
        $relPath = $relHit.FullName
    } else {
        $owner = New-TopOwner
        try {
            $ask = [System.Windows.Forms.MessageBox]::Show(
                $owner,
                "Optional: Did you already download Honkai-Impact-3rd-nx-v1.0.zip from GitHub Releases?\`r\`n\`r\`nClick Yes to select it now (recommended - installs .nro, shaders.dkpack, config.txt and 7 Switch-patched server70 scripts).\`r\`nClick No to skip and overlay it later.",
                'Honkai Impact 3rd v7.0 Switch Installer',
                [System.Windows.Forms.MessageBoxButtons]::YesNo,
                [System.Windows.Forms.MessageBoxIcon]::Question
            )
            if ($ask -eq [System.Windows.Forms.DialogResult]::Yes) {
                $relPath = Pick-File 'Select Honkai-Impact-3rd-nx-v1.0.zip (optional)' 'ZIP archives (*.zip)|*.zip|All files (*.*)|*.*' $scriptDir
            }
        } finally {
            $owner.Dispose()
        }
    }
}
if ($relPath -and -not (Test-Path -LiteralPath $relPath)) { $relPath = $null }

# 4. Resolve destination folder
$outRoot = $env:BH3_OUT
if (-not $outRoot) {
    Write-Host 'Select output folder (any PC folder for faster SSD copy, or Switch SD card root)...'
    $outRoot = Pick-Folder 'Select output folder (PC SSD/HDD folder OR Switch SD card root sdmc:/)' $scriptDir
    if (-not $outRoot) { Write-Host 'Cancelled (no output folder selected).' -ForegroundColor Yellow; exit 1 }
}
$outApp = Normalize-OutApp $outRoot

Write-Host "APK      : $apkPath"
Write-Host "Resources: $resPath"
Write-Host "Release  : $(if ($relPath) { $relPath } else { '(none - extract Honkai-Impact-3rd-nx-v1.0.zip later)' })"
Write-Host "Output   : $outApp"
Write-Host ''

# Create base directories
foreach ($sub in @('lib', 'server70', 'python', 'files', 'resources', 'save', 'cache', 'logs', 'logs\\shaders', 'logs\\dumped_shaders')) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::Combine($outApp, $sub))
}

$buf = New-Object byte[] (4 * 1024 * 1024)
$swTotal = [System.Diagnostics.Stopwatch]::StartNew()

# Open and validate APK
Write-Host '[0/5] Validating APK and resources ZIP64...' -ForegroundColor Cyan
$apkZip = [IO.Compression.ZipFile]::OpenRead($apkPath)
$resZip = [IO.Compression.ZipFile]::OpenRead($resPath)
$relZip = $null
try {
    $hasIl2 = $false; $hasUni = $false; $hasSrv = $false
    $apkLibs = New-Object System.Collections.Generic.List[object]
    $apkSrv = New-Object System.Collections.Generic.List[object]
    $apkPy = New-Object System.Collections.Generic.List[object]
    $apkAssets = New-Object System.Collections.Generic.List[object]

    foreach ($e in $apkZip.Entries) {
        $n = $e.FullName
        if ($n.EndsWith('/')) { continue }
        if ($n -eq 'lib/arm64-v8a/libil2cpp.so') { $hasIl2 = $true }
        elseif ($n -eq 'lib/arm64-v8a/libunity.so') { $hasUni = $true }
        if ($n.StartsWith('lib/arm64-v8a/')) {
            $bn = $n.Substring($n.LastIndexOf('/') + 1)
            if ($KeepLibs.Contains($bn)) { $apkLibs.Add($e) }
        } elseif ($n.StartsWith('assets/server70/')) {
            $hasSrv = $true
            $apkSrv.Add($e)
        } elseif ($n.StartsWith('assets/chaquopy/')) {
            $apkPy.Add($e)
        } elseif ($n.StartsWith('assets/') -and -not $n.StartsWith('assets/Video/')) {
            $apkAssets.Add($e)
        }
    }
    if (-not $hasIl2 -or -not $hasUni -or -not $hasSrv) {
        throw 'APK validation failed: missing libil2cpp.so / libunity.so / assets/server70/. Wrong version or 32-bit APK.'
    }

    $hasXmf = $false; $hasVer = $false
    $resKeep = New-Object System.Collections.Generic.List[object]
    $cnStubs = New-Object System.Collections.Generic.List[object]
    $verifyEntry = $null

    foreach ($e in $resZip.Entries) {
        $n = $e.FullName
        if ($n.EndsWith('/')) { continue }
        if ($n -eq 'StreamingAsb/android/Blocks_7_0.xmf') { $hasXmf = $true }
        if ($n -eq 'Data/Verify.txt') { $hasVer = $true; $verifyEntry = $e }
        if (Want-Resource $n) {
            $resKeep.Add($e)
        } elseif ((Is-CnPck $n) -and ($Voice -eq 'jp' -or $Voice -eq 'none')) {
            $cnStubs.Add($e)
        }
    }
    if (-not $hasXmf -or -not $hasVer) {
        throw 'Resources ZIP validation failed: missing StreamingAsb/android/Blocks_7_0.xmf or Data/Verify.txt.'
    }

    Write-Host ("  APK OK ({0} entries) | Resources ZIP64 OK ({1} entries, keep={2}, cn_stubs={3})" -f $apkZip.Entries.Count, $resZip.Entries.Count, $resKeep.Count, $cnStubs.Count) -ForegroundColor Green

    # [1/5] Libraries
    Write-Host ("[1/5] Extracting {0} arm64-v8a libraries..." -f $apkLibs.Count) -ForegroundColor Cyan
    foreach ($e in $apkLibs) {
        $bn = $e.FullName.Substring($e.FullName.LastIndexOf('/') + 1)
        $dst = [IO.Path]::Combine($outApp, 'lib', $bn)
        if ($Resume -and [IO.File]::Exists($dst) -and ([IO.FileInfo]::new($dst)).Length -eq $e.Length) { continue }
        $src = $e.Open()
        try {
            $fs = [IO.File]::Create($dst)
            try { Copy-StreamWithBuf $src $fs $buf } finally { $fs.Dispose() }
        } finally { $src.Dispose() }
    }

    # [2/5] server70 + Python 3.11
    Write-Host ("[2/5] Extracting {0} server70 + {1} Python 3.11 files..." -f $apkSrv.Count, $apkPy.Count) -ForegroundColor Cyan
    foreach ($e in $apkSrv) {
        $rel = $e.FullName.Substring('assets/server70/'.Length) -replace '/', '\\'
        $dst = [IO.Path]::Combine($outApp, 'server70', $rel)
        if ($Resume -and [IO.File]::Exists($dst) -and ([IO.FileInfo]::new($dst)).Length -eq $e.Length) { continue }
        Ensure-ParentDir $dst
        $src = $e.Open()
        try {
            $fs = [IO.File]::Create($dst)
            try { Copy-StreamWithBuf $src $fs $buf } finally { $fs.Dispose() }
        } finally { $src.Dispose() }
    }
    foreach ($e in $apkPy) {
        $rel = $e.FullName.Substring('assets/chaquopy/'.Length) -replace '/', '\\'
        $dst = [IO.Path]::Combine($outApp, 'python', $rel)
        if ($Resume -and [IO.File]::Exists($dst) -and ([IO.FileInfo]::new($dst)).Length -eq $e.Length) { continue }
        Ensure-ParentDir $dst
        $src = $e.Open()
        try {
            $fs = [IO.File]::Create($dst)
            try { Copy-StreamWithBuf $src $fs $buf } finally { $fs.Dispose() }
        } finally { $src.Dispose() }
    }

    # Unpack native Python stdlib extensions (including _sqlite3, _socket, _ssl) from stdlib-arm64-v8a.imy
    $stdlibImy = [IO.Path]::Combine($outApp, 'python', 'stdlib-arm64-v8a.imy')
    if ([IO.File]::Exists($stdlibImy)) {
        $pyStdNative = [IO.Path]::Combine($outApp, 'python', 'stdlib-native', 'arm64-v8a')
        [void][IO.Directory]::CreateDirectory($pyStdNative)
        $imyZip = [IO.Compression.ZipFile]::OpenRead($stdlibImy)
        $imyCount = 0
        try {
            foreach ($se in $imyZip.Entries) {
                if ($se.FullName.EndsWith('/')) { continue }
                $sdst = [IO.Path]::Combine($pyStdNative, ($se.FullName -replace '/', '\\'))
                if ($Resume -and [IO.File]::Exists($sdst) -and ([IO.FileInfo]::new($sdst)).Length -eq $se.Length) {
                    $imyCount++
                    continue
                }
                Ensure-ParentDir $sdst
                $ssrc = $se.Open()
                try {
                    $sfs = [IO.File]::Create($sdst)
                    try { Copy-StreamWithBuf $ssrc $sfs $buf } finally { $sfs.Dispose() }
                } finally { $ssrc.Dispose() }
                $imyCount++
            }
        } finally {
            $imyZip.Dispose()
        }
        Write-Host ("  Unpacked {0} native Python stdlib modules -> python\\stdlib-native\\arm64-v8a\\" -f $imyCount) -ForegroundColor Green
    }

    # [3/5] Build pure-STORED (METHOD=0) base.apk directly (PS 5.1 NoCompression writes DEFLATE!)
    $baseApk = [IO.Path]::Combine($outApp, 'base.apk')
    $baseTmp = $baseApk + '.tmp'
    Write-Host ("[3/5] Building pure-STORED base.apk ({0} assets, METHOD=0)..." -f $apkAssets.Count) -ForegroundColor Cyan
    if ([IO.File]::Exists($baseTmp)) { Remove-Item -LiteralPath $baseTmp -Force }
    $cdRecords = New-Object System.Collections.Generic.List[object]
    $ofs = [long]0
    $zStream = New-Object IO.FileStream($baseTmp, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::None, 1048576)
    $bw = New-Object IO.BinaryWriter($zStream)
    try {
        foreach ($e in $apkAssets) {
            $nameBytes = $Utf8NoBom.GetBytes($e.FullName)
            $crc = Get-EntryCrc32 $e
            $len = [uint32]$e.Length
            $localOff = [uint32]$ofs
            $isLoose = ($e.FullName -eq 'assets/bin/Data/boot.config' -or $e.FullName -eq 'assets/bin/Data/Managed/Metadata/global-metadata.dat')
            $looseFs = $null
            if ($isLoose) {
                $looseDst = [IO.Path]::Combine($outApp, ($e.FullName -replace '/', '\\'))
                Ensure-ParentDir $looseDst
                $looseFs = [IO.File]::Create($looseDst)
            }

            # Local File Header (30 bytes + nameBytes)
            $bw.Write([uint32]0x04034b50)
            $bw.Write([uint16]20)      # version needed
            $bw.Write([uint16]0x0800)  # UTF-8 filename flag
            $bw.Write([uint16]0)       # method = STORED (0)
            $bw.Write([uint16]0)       # mod time
            $bw.Write([uint16]0x5421)  # mod date
            $bw.Write([uint32]$crc)
            $bw.Write([uint32]$len)
            $bw.Write([uint32]$len)
            $bw.Write([uint16]$nameBytes.Length)
            $bw.Write([uint16]0)       # extra len
            $bw.Write($nameBytes)
            $bw.Flush()

            $written = [long]0
            $src = $e.Open()
            try {
                while ($true) {
                    $n = $src.Read($buf, 0, $buf.Length)
                    if ($n -le 0) { break }
                    $zStream.Write($buf, 0, $n)
                    if ($looseFs) { $looseFs.Write($buf, 0, $n) }
                    $written += $n
                }
            } finally {
                $src.Dispose()
                if ($looseFs) { $looseFs.Dispose() }
            }
            if ($written -ne [long]$len) {
                throw "Size mismatch writing $($e.FullName) into base.apk ($written vs $len)"
            }
            $ofs += 30 + $nameBytes.Length + $written
            $cdRecords.Add([pscustomobject]@{
                NameBytes = $nameBytes
                Crc = $crc
                Len = $len
                Off = $localOff
            })
        }

        $cdStart = [uint32]$ofs
        foreach ($r in $cdRecords) {
            # Central Directory Header (46 bytes + nameBytes)
            $bw.Write([uint32]0x02014b50)
            $bw.Write([uint16]20)      # version made by
            $bw.Write([uint16]20)      # version needed
            $bw.Write([uint16]0x0800)  # UTF-8 flag
            $bw.Write([uint16]0)       # method = STORED (0)
            $bw.Write([uint16]0)       # mod time
            $bw.Write([uint16]0x5421)  # mod date
            $bw.Write([uint32]$r.Crc)
            $bw.Write([uint32]$r.Len)
            $bw.Write([uint32]$r.Len)
            $bw.Write([uint16]$r.NameBytes.Length)
            $bw.Write([uint16]0)       # extra len
            $bw.Write([uint16]0)       # comment len
            $bw.Write([uint16]0)       # disk start
            $bw.Write([uint16]0)       # internal attr
            $bw.Write([uint32]0)       # external attr
            $bw.Write([uint32]$r.Off)
            $bw.Write($r.NameBytes)
            $ofs += 46 + $r.NameBytes.Length
        }
        $cdSize = [uint32]($ofs - [long]$cdStart)

        # End of Central Directory (22 bytes)
        $bw.Write([uint32]0x06054b50)
        $bw.Write([uint16]0)
        $bw.Write([uint16]0)
        $bw.Write([uint16]$cdRecords.Count)
        $bw.Write([uint16]$cdRecords.Count)
        $bw.Write([uint32]$cdSize)
        $bw.Write([uint32]$cdStart)
        $bw.Write([uint16]0)
        $bw.Flush()
    } finally {
        $bw.Dispose()
        $zStream.Dispose()
    }
    if ([IO.File]::Exists($baseApk)) { Remove-Item -LiteralPath $baseApk -Force }
    Move-Item -LiteralPath $baseTmp -Destination $baseApk -Force
    Write-Host ("  base.apk OK ({0}, {1} entries, pure STORED)" -f (Fmt-Bytes (([IO.FileInfo]::new($baseApk)).Length)), $cdRecords.Count) -ForegroundColor Green

    # [4/5] Stream resources ZIP64
    $resPlan = $resKeep
    if ($smokeMax -gt 0) {
        $picked = New-Object System.Collections.Generic.List[object]
        $pickedSet = New-Object 'System.Collections.Generic.HashSet[string]'
        if ($verifyEntry) { $picked.Add($verifyEntry); [void]$pickedSet.Add($verifyEntry.FullName) }
        # Pick the last entry (past 4 GB ZIP64 offset) to prove 64-bit seeking works
        for ($i = $resKeep.Count - 1; $i -ge 0; $i--) {
            $cand = $resKeep[$i]
            if (-not $pickedSet.Contains($cand.FullName) -and $cand.Length -lt 10485760) {
                $picked.Add($cand); [void]$pickedSet.Add($cand.FullName)
                break
            }
        }
        foreach ($cand in $resKeep) {
            if ($picked.Count -ge $smokeMax) { break }
            if (-not $pickedSet.Contains($cand.FullName) -and $cand.Length -lt 10485760) {
                $picked.Add($cand); [void]$pickedSet.Add($cand.FullName)
            }
        }
        $resPlan = $picked
        Write-Host ("[4/5] SMOKE MODE: extracting {0} selected entries from ZIP64 (incl. Verify.txt + tail entry)..." -f $resPlan.Count) -ForegroundColor Yellow
    } else {
        Write-Host ("[4/5] Streaming {0} files from ZIP64..." -f $resPlan.Count) -ForegroundColor Cyan
    }

    $totalResBytes = [double]0
    foreach ($e in $resPlan) { $totalResBytes += [double]$e.Length }
    $doneResBytes = [double]0
    $doneResFiles = 0
    $swRes = [System.Diagnostics.Stopwatch]::StartNew()

    foreach ($e in $resPlan) {
        $n = $e.FullName
        $isVerify = ($n -eq 'Data/Verify.txt')
        $toFiles = $isVerify -or $n.StartsWith('Data/data/') -or $n.StartsWith('StreamingAsb/') -or $n.StartsWith('assets/Video/') -or $n.StartsWith('assets/Audio/')
        $subBase = if ($toFiles) { 'files' } else { 'resources' }
        $dst = [IO.Path]::Combine($outApp, $subBase, ($n -replace '/', '\\'))

        if ($isVerify) {
            Ensure-ParentDir $dst
            $src = $e.Open()
            try {
                $ms = New-Object IO.MemoryStream
                try {
                    Copy-StreamWithBuf $src $ms $buf
                    $txt = $Utf8NoBom.GetString($ms.ToArray())
                } finally { $ms.Dispose() }
            } finally { $src.Dispose() }
            $txt = $txt.Replace("\`r\`n", "\`n").Replace("\`r", "\`n").Replace($VerifyOld, $VerifyNew)
            [IO.File]::WriteAllBytes($dst, $Utf8NoBom.GetBytes($txt))
            $doneResFiles++
            $doneResBytes += [double]$e.Length
            continue
        }

        if ($Resume -and [IO.File]::Exists($dst) -and ([IO.FileInfo]::new($dst)).Length -eq $e.Length) {
            $doneResFiles++
            $doneResBytes += [double]$e.Length
            continue
        }

        Ensure-ParentDir $dst
        $src = $e.Open()
        try {
            $fs = [IO.File]::Create($dst)
            try { Copy-StreamWithBuf $src $fs $buf } finally { $fs.Dispose() }
        } finally { $src.Dispose() }

        $doneResFiles++
        $doneResBytes += [double]$e.Length
        if (($doneResFiles % 100) -eq 0 -or $doneResFiles -eq $resPlan.Count) {
            $secs = [Math]::Max(0.001, $swRes.Elapsed.TotalSeconds)
            $spd = ($doneResBytes / 1048576.0) / $secs
            $pct = if ($totalResBytes -gt 0) { ($doneResBytes / $totalResBytes) * 100.0 } else { 100.0 }
            Write-Host ("  [{0:N1}%] {1}/{2} files | {3} / {4} | {5:N1} MB/s" -f $pct, $doneResFiles, $resPlan.Count, (Fmt-Bytes $doneResBytes), (Fmt-Bytes $totalResBytes), $spd)
        }
    }

    if ($cnStubs.Count -gt 0) {
        $stubList = if ($smokeMax -gt 0) { $cnStubs | Select-Object -First 2 } else { $cnStubs }
        Write-Host ("  Writing {0} Wwise AKPK stubs (60 B each) for skipped CN voices..." -f @($stubList).Count)
        foreach ($e in $stubList) {
            $dst = [IO.Path]::Combine($outApp, 'files', ($e.FullName -replace '/', '\\'))
            Ensure-ParentDir $dst
            [IO.File]::WriteAllBytes($dst, $CnStubBytes)
        }
    }

    # [5/5] Overlay optional Release ZIP last (preserves 7 Switch-patched server70 scripts)
    if ($relPath) {
        $relZip = [IO.Compression.ZipFile]::OpenRead($relPath)
        $relCount = 0
        Write-Host ("[5/5] Overlaying Release ZIP ({0})..." -f $relPath) -ForegroundColor Cyan
        $prefix = 'switch/Honkai-Impact-3rd-nx/'
        foreach ($e in $relZip.Entries) {
            $n = $e.FullName
            if ($n.EndsWith('/')) { continue }
            $idx = $n.IndexOf($prefix)
            $rel = if ($idx -ge 0) { $n.Substring($idx + $prefix.Length) } else { $n }
            if (-not $rel) { continue }
            $dst = [IO.Path]::Combine($outApp, ($rel -replace '/', '\\'))
            Ensure-ParentDir $dst
            $src = $e.Open()
            try {
                $fs = [IO.File]::Create($dst)
                try { Copy-StreamWithBuf $src $fs $buf } finally { $fs.Dispose() }
            } finally { $src.Dispose() }
            $relCount++
        }
        Write-Host ("  Release overlay OK ({0} files)." -f $relCount) -ForegroundColor Green
    } else {
        Write-Host '[5/5] No Release ZIP selected - remember to extract Honkai-Impact-3rd-nx-v1.0.zip to sdmc:/ (overwrite)!' -ForegroundColor Yellow
    }
} finally {
    if ($relZip) { $relZip.Dispose() }
    if ($resZip) { $resZip.Dispose() }
    if ($apkZip) { $apkZip.Dispose() }
}

$swTotal.Stop()
Write-Host ''
Write-Host '================================================================' -ForegroundColor Green
Write-Host ("  ALL DONE in {0:N1}s!" -f $swTotal.Elapsed.TotalSeconds) -ForegroundColor Green
Write-Host "  Output: $outApp" -ForegroundColor Green
Write-Host '  Next steps:' -ForegroundColor White
Write-Host '  1. Copy switch\\Honkai-Impact-3rd-nx\\ to sdmc:\\switch\\ on your SD card.' -ForegroundColor White
Write-Host '  2. If Release ZIP was skipped, extract Honkai-Impact-3rd-nx-v1.0.zip to sdmc:\\ (overwrite).' -ForegroundColor White
Write-Host '  3. On Switch, hold R when opening any title for Full RAM hbmenu (no Applet Mode).' -ForegroundColor White
Write-Host '================================================================' -ForegroundColor Green
`;
  return script.replace(/\r?\n/g, '\r\n');
}

function downloadWindowsBatInstaller() {
  const voice = $('opt-voice').value;
  const keepCg = $('opt-keep-cg').checked;
  const resume = $('opt-resume').checked;
  const bat = buildWindowsBatInstaller({ voice, keepCg, resume });
  const blob = new Blob([bat], { type: 'application/octet-stream' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'install_bh3_nx.bat';
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  log(`Downloaded install_bh3_nx.bat (voice=${voice}, keep_cg=${keepCg}, resume=${resume}). Double-click to run!`, 'ok');
}

function downloadPythonInstaller() {
  const voice = $('opt-voice').value;
  const keepCg = $('opt-keep-cg').checked ? 'True' : 'False';
  const script = `#!/usr/bin/env python3
"""Offline Honkai Impact 3rd v7.0 Switch SD Installer (generated by Web Installer).
Usage: python install_bh3_nx.py
Place bh3_global_local_signed_1.0(1).apk and bh3-2023-resources(1).zip in the same folder.
"""
import shutil, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
APK = HERE / "bh3_global_local_signed_1.0(1).apk"
RES = HERE / "bh3-2023-resources(1).zip"
OUT = HERE / "switch" / "Honkai-Impact-3rd-nx"
VOICE = "${voice}"
KEEP_CG = ${keepCg}

KEEP_LIBS = {
${Array.from(KEEP_LIBS).map((x) => `    "${x}",`).join('\n')}
}
CN_STUB = bytes.fromhex("414b504b340000000100000014000000040000000400000004000000010000000c000000000000007366780000000000000000000000000000000000")

def want(name):
    if name.startswith("assets/Video/") and name.lower().endswith(".usm"):
        return True if "/PV_7.0_" in name else KEEP_CG
    if name.startswith("assets/Audio/") and name.lower().endswith(".pck"):
        bn = name.split("/")[-1]
        if "_JP_" in bn or "_JP." in bn: return VOICE in ("jp", "all")
        if "_CN_" in bn or "_CN." in bn: return VOICE in ("cn", "all")
    return True

def main():
    assert APK.exists(), f"Missing {APK}"
    assert RES.exists(), f"Missing {RES}"
    for d in ("lib", "server70", "python", "files", "resources", "save", "cache", "logs"):
        (OUT / d).mkdir(parents=True, exist_ok=True)
    print(f"[1/2] Processing {APK.name}...")
    with zipfile.ZipFile(APK, "r") as zin, zipfile.ZipFile(OUT / "base.apk", "w", zipfile.ZIP_STORED) as zout:
        for i in zin.infolist():
            n = i.filename
            if n.endswith("/"): continue
            if n.startswith("lib/arm64-v8a/"):
                bn = n.split("/")[-1]
                if bn in KEEP_LIBS:
                    with zin.open(i) as fi, open(OUT / "lib" / bn, "wb") as fo:
                        shutil.copyfileobj(fi, fo, 1048576)
            elif n.startswith("assets/server70/"):
                dst = OUT / "server70" / n[len("assets/server70/"):]
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(zin.read(i))
            elif n.startswith("assets/chaquopy/"):
                dst = OUT / "python" / n[len("assets/chaquopy/"):]
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(zin.read(i))
                if n == "assets/chaquopy/stdlib-arm64-v8a.imy":
                    nat_dir = OUT / "python" / "stdlib-native" / "arm64-v8a"
                    nat_dir.mkdir(parents=True, exist_ok=True)
                    with zipfile.ZipFile(dst, "r") as zimy:
                        for sub in zimy.infolist():
                            if sub.filename.endswith("/"): continue
                            sdst = nat_dir / sub.filename
                            sdst.parent.mkdir(parents=True, exist_ok=True)
                            sdst.write_bytes(zimy.read(sub))
            elif n.startswith("assets/") and not n.startswith("assets/Video/"):
                raw = zin.read(i)
                if n in ("assets/bin/Data/boot.config", "assets/bin/Data/Managed/Metadata/global-metadata.dat"):
                    dst = OUT / n
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(raw)
                zi = zipfile.ZipInfo(n); zi.compress_type = zipfile.ZIP_STORED
                zout.writestr(zi, raw)
    print(f"[2/2] Streaming {RES.name} (voice={VOICE}, keep_cg={KEEP_CG})...")
    with zipfile.ZipFile(RES, "r") as zr:
        for idx, i in enumerate(zr.infolist(), 1):
            n = i.filename
            if n.endswith("/"): continue
            is_v = (n == "Data/Verify.txt")
            base = (OUT / "files") if (n.startswith(("Data/data/", "StreamingAsb/", "assets/Video/", "assets/Audio/")) or is_v) else (OUT / "resources")
            dst = base / n
            if not want(n):
                bn = n.split("/")[-1]
                if n.startswith("assets/Audio/") and bn.lower().endswith(".pck") and ("_CN_" in bn or "_CN." in bn) and VOICE in ("jp", "none"):
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(CN_STUB)
                continue
            if not is_v and dst.exists() and dst.stat().st_size == i.file_size:
                continue
            dst.parent.mkdir(parents=True, exist_ok=True)
            if is_v:
                txt = zr.read(i).decode("utf-8", errors="replace").replace("\\r\\n", "\\n").replace("\\r", "\\n")
                txt = txt.replace("/storage/emulated/0/Android/data/com.miHoYo.enterprise.NGHSoD/files/", "/switch/Honkai-Impact-3rd-nx/files/")
                dst.write_text(txt, encoding="utf-8")
            else:
                with zr.open(i) as fi, open(dst, "wb") as fo:
                    shutil.copyfileobj(fi, fo, 1048576)
            if idx % 200 == 0: print(f"  ... {idx} entries processed")
    print(f"DONE -> {OUT}\\nNow extract Honkai-Impact-3rd-nx-v1.0.zip to sdmc:/ (overwrite)!")

if __name__ == "__main__":
    main()
`;
  const blob = new Blob([script], { type: 'text/x-python' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'install_bh3_nx.py';
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  log('Downloaded install_bh3_nx.py offline installer.', 'ok');
}

// Wire events
$('btn-lang-vi').addEventListener('click', () => applyLang('vi'));
$('btn-lang-en').addEventListener('click', () => applyLang('en'));
$('input-apk').addEventListener('change', onPickApk);
$('input-res').addEventListener('change', onPickRes);
$('input-rel').addEventListener('change', onPickRel);
$('opt-voice').addEventListener('change', updateEstimate);
$('opt-keep-cg').addEventListener('change', updateEstimate);
$('btn-dest').addEventListener('click', onPickDest);
$('btn-start').addEventListener('click', startInstall);
$('btn-cancel').addEventListener('click', () => { if (state.abortCtrl) state.abortCtrl.abort(); });
$('btn-bat-dl').addEventListener('click', downloadWindowsBatInstaller);
if ($('btn-bat-dl-top')) $('btn-bat-dl-top').addEventListener('click', downloadWindowsBatInstaller);
$('btn-py-dl').addEventListener('click', downloadPythonInstaller);
if ($('btn-py-dl-top')) $('btn-py-dl-top').addEventListener('click', downloadPythonInstaller);

applyLang('vi');
updateEstimate();
log('Ready. Select bh3_global_local_signed_1.0(1).apk and bh3-2023-resources(1).zip to begin.');
