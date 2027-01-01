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
    compatNo: 'Trình duyệt này chưa hỗ trợ ghi trực tiếp thư mục (showDirectoryPicker). Hãy dùng Chrome / Edge / Brave trên PC, hoặc bấm "Tải script Python offline (.py)" ở bước 3.',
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
    compatNo: 'This browser does not support direct folder access (showDirectoryPicker). Please use Chrome / Edge / Brave on desktop, or click "Download Offline Python Script (.py)" in Step 3.',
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
  const el = $('compat-banner');
  if (hasFS && hasDS) {
    el.className = 'banner ok';
    el.textContent = I18N[curLang].compatOk;
  } else {
    el.className = 'banner warn';
    el.textContent = I18N[curLang].compatNo;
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
$('btn-py-dl').addEventListener('click', downloadPythonInstaller);

applyLang('vi');
updateEstimate();
log('Ready. Select bh3_global_local_signed_1.0(1).apk and bh3-2023-resources(1).zip to begin.');
