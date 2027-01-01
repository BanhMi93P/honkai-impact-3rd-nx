/* bh3_server70.c -- Embedded Chaquopy Python 3.11 offline server70 host
 * for Honkai Impact 3rd v7.0 on Nintendo Switch (100% in-process bh3_vloop). */
#include "bh3_server70.h"
#include "bh3_vloop.h"
#include "hf_log.h"
#include "hf_root.h"
#include "libc_shim.h"
#include "so_util.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

static uint8_t g_py_tls[HF_BIONIC_TLS_SIZE] __attribute__((aligned(16)));

static HfSoModule g_mod_crypto;
static HfSoModule g_mod_ssl;
static HfSoModule g_mod_sqlite3;
static HfSoModule g_mod_python;

typedef struct {
  const char *mod_name;
  const char *dir_rel;
  const char *so_file;
} PyExtSpec;

static const PyExtSpec kPyExts[] = {
  /* From python/bootstrap-native/arm64-v8a/ */
  { "_bz2",       "python/bootstrap-native/arm64-v8a", "_bz2.cpython-311.so" },
  { "_datetime",  "python/bootstrap-native/arm64-v8a", "_datetime.cpython-311.so" },
  { "_lzma",      "python/bootstrap-native/arm64-v8a", "_lzma.cpython-311.so" },
  { "_random",    "python/bootstrap-native/arm64-v8a", "_random.cpython-311.so" },
  { "_sha512",    "python/bootstrap-native/arm64-v8a", "_sha512.cpython-311.so" },
  { "_struct",    "python/bootstrap-native/arm64-v8a", "_struct.cpython-311.so" },
  { "binascii",   "python/bootstrap-native/arm64-v8a", "binascii.cpython-311.so" },
  { "math",       "python/bootstrap-native/arm64-v8a", "math.cpython-311.so" },
  { "mmap",       "python/bootstrap-native/arm64-v8a", "mmap.cpython-311.so" },
  { "zlib",       "python/bootstrap-native/arm64-v8a", "zlib.cpython-311.so" },
  /* From python/stdlib-native/arm64-v8a/ (extracted from stdlib-arm64-v8a.imy) */
  { "_bisect",          "python/stdlib-native/arm64-v8a", "_bisect.cpython-311.so" },
  { "_blake2",          "python/stdlib-native/arm64-v8a", "_blake2.cpython-311.so" },
  { "_contextvars",     "python/stdlib-native/arm64-v8a", "_contextvars.cpython-311.so" },
  { "_hashlib",         "python/stdlib-native/arm64-v8a", "_hashlib.cpython-311.so" },
  { "_heapq",           "python/stdlib-native/arm64-v8a", "_heapq.cpython-311.so" },
  { "_json",            "python/stdlib-native/arm64-v8a", "_json.cpython-311.so" },
  { "_md5",             "python/stdlib-native/arm64-v8a", "_md5.cpython-311.so" },
  { "_opcode",          "python/stdlib-native/arm64-v8a", "_opcode.cpython-311.so" },
  { "_posixsubprocess", "python/stdlib-native/arm64-v8a", "_posixsubprocess.cpython-311.so" },
  { "_queue",           "python/stdlib-native/arm64-v8a", "_queue.cpython-311.so" },
  { "_sha1",            "python/stdlib-native/arm64-v8a", "_sha1.cpython-311.so" },
  { "_sha256",          "python/stdlib-native/arm64-v8a", "_sha256.cpython-311.so" },
  { "_sha3",            "python/stdlib-native/arm64-v8a", "_sha3.cpython-311.so" },
  { "_socket",          "python/stdlib-native/arm64-v8a", "_socket.cpython-311.so" },
  { "_sqlite3",         "python/stdlib-native/arm64-v8a", "_sqlite3.cpython-311.so" },
  { "_ssl",             "python/stdlib-native/arm64-v8a", "_ssl.cpython-311.so" },
  { "_typing",          "python/stdlib-native/arm64-v8a", "_typing.cpython-311.so" },
  { "array",            "python/stdlib-native/arm64-v8a", "array.cpython-311.so" },
  { "fcntl",            "python/stdlib-native/arm64-v8a", "fcntl.cpython-311.so" },
  { "select",           "python/stdlib-native/arm64-v8a", "select.cpython-311.so" },
  { "unicodedata",      "python/stdlib-native/arm64-v8a", "unicodedata.cpython-311.so" },
};

#define PY_EXT_COUNT ((int)(sizeof(kPyExts) / sizeof(kPyExts[0])))
static HfSoModule g_mod_exts[PY_EXT_COUNT];

typedef wchar_t *(*FnDecodeLocale)(const char *arg, size_t *size);
typedef void     (*FnSetPythonHome)(const wchar_t *home);
typedef void     (*FnSetPath)(const wchar_t *path);
typedef int      (*FnAppendInittab)(const char *name, void *(*initfunc)(void));
typedef void     (*FnInitializeEx)(int initsigs);
typedef int      (*FnRunSimpleString)(const char *cmd);

static FnDecodeLocale    g_pDecodeLocale = NULL;
static FnSetPythonHome   g_pSetHome      = NULL;
static FnSetPath         g_pSetPath      = NULL;
static FnInitializeEx    g_pInitEx       = NULL;
static FnRunSimpleString g_pRunStr       = NULL;

static pthread_t g_srv_thr;
static volatile int g_srv_started = 0;
static volatile int g_srv_ready   = 0;

static const char *bh3_unix_root(void) {
  const char *r = hf_root_dir();
  return (strncmp(r, "sdmc:", 5) == 0) ? (r + 5) : r;
}

static int load_py_lib(HfSoModule *mod, const char *rel, const char *label, int run_ctors) {
  char path[640];
  if (hf_root_path(path, sizeof(path), rel) != 0) return -1;
  FILE *fp = fopen(path, "rb");
  if (!fp) {
    hf_log_printf("[server70/ERR] missing %s\n", path);
    return -1;
  }
  fclose(fp);
  int rc = hf_so_load_and_map(mod, path, label);
  if (rc != 0) {
    hf_log_printf("[server70/ERR] load %s failed rc=%d\n", label, rc);
    return rc;
  }
  if (run_ctors) hf_so_run_init_array(mod);
  return 0;
}

static void *bh3_server70_thread(void *arg) {
  (void)arg;
  hf_install_bionic_tls(g_py_tls);
  hf_gc_register_thread(pthread_self());
  Thread *self = threadGetSelf();
  if (self) {
    svcSetThreadCoreMask(self->handle, 2, 0x7u);
  }

  const char *unix_root = bh3_unix_root();
  char py_home[640], cache_dir[640], stdlib_zip[640], boot_zip[640], py_path[2048];
  snprintf(py_home, sizeof(py_home), "%s/python", unix_root);
  snprintf(cache_dir, sizeof(cache_dir), "%s/cache", unix_root);
  snprintf(stdlib_zip, sizeof(stdlib_zip), "%s/python/stdlib-common.imy", unix_root);
  snprintf(boot_zip, sizeof(boot_zip), "%s/python/bootstrap.imy", unix_root);
  snprintf(py_path, sizeof(py_path), "%s:%s:%s", stdlib_zip, boot_zip, unix_root);

  setenv("PYTHONHOME", py_home, 1);
  setenv("PYTHONNOUSERSITE", "1", 1);
  setenv("PYTHONUNBUFFERED", "1", 1);
  setenv("HOME", unix_root, 1);
  setenv("TMPDIR", cache_dir, 1);

  wchar_t *whome = g_pDecodeLocale(py_home, NULL);
  wchar_t *wpath = g_pDecodeLocale(py_path, NULL);
  if (whome) g_pSetHome(whome);
  if (wpath) g_pSetPath(wpath);

  hf_log_printf("[server70] Calling Py_InitializeEx(0) (home=%s path=%s)...\n", py_home, py_path);
  hf_log_flush_all();
  g_pInitEx(0);
  hf_log_printf("[server70] Py_InitializeEx(0) DONE! Launching server70.run_server70.main()...\n");
  hf_log_flush_all();

  char py_script[8192];
  snprintf(
      py_script, sizeof(py_script),
      "import os, sys, traceback\n"
      "root = r'%s'\n"
      "log_path = root + '/logs/server70.log'\n"
      "os.makedirs(root + '/save', exist_ok=True)\n"
      "os.makedirs(root + '/logs', exist_ok=True)\n"
      "lf = open(log_path, 'w', encoding='utf-8', buffering=8192)\n"
      "sys.stdout = lf\n"
      "sys.stderr = lf\n"
      "print('[py] server70 bootstrap starting, python=' + sys.version, flush=True)\n"
      "print('[py] sys.path=' + repr(sys.path), flush=True)\n"
      "try:\n"
      "    if root not in sys.path:\n"
      "        sys.path.insert(0, root)\n"
      "    res = root + '/resources'\n"
      "    ss  = res + '/server-static'\n"
      "    sys.argv = [\n"
      "        'run_server70.py',\n"
      "        '--host', '127.0.0.1',\n"
      "        '--bind', '127.0.0.1',\n"
      "        '--http-port', '8081',\n"
      "        '--game-port', '16100',\n"
      "        '--static-root', ss,\n"
      "        '--static-overlay', res,\n"
      "        '--asset-bundle-base', '/asset_bundle/usa01/1.1',\n"
      "        '--state-file', root + '/save/player.sqlite3',\n"
      "        '--static-map', '/asset_bundle/usa01/1.1/data/editor_compressed/data/=' + root + '/files/Data/data',\n"
      "        '--static-map', '/asset_bundle/overseas01/1.1/data/editor_compressed/data/=' + root + '/files/Data/data',\n"
      "        '--static-map', '/asset_bundle/usa01/1.1/data/=' + ss + '/asset_bundle/overseas01/1.1/data',\n"
      "        '--static-map', '/asset_bundle/overseas01/1.1/data/=' + ss + '/asset_bundle/overseas01/1.1/data',\n"
      "        '--static-map', '/asset_bundle/usa01/1.1/event/=' + ss + '/asset_bundle/android01/1.0/event',\n"
      "        '--static-map', '/asset_bundle/overseas01/1.1/event/=' + ss + '/asset_bundle/android01/1.0/event',\n"
      "        '--static-map', '/asset_bundle/usa01/1.1/ai/=' + ss + '/asset_bundle/android01/1.0/ai',\n"
      "        '--static-map', '/asset_bundle/overseas01/1.1/ai/=' + ss + '/asset_bundle/android01/1.0/ai',\n"
      "        '--static-map', '/com.miHoYo.bh3oversea/Video/=' + root + '/files/assets/Video',\n"
      "        '--static-map', '/tmp/com.miHoYo.bh3global/StreamingAsb/7_0_0/android/HD/asb/=' + ss + '/tmp/Original/StreamingAsb/7_0_0/android/HD/asb',\n"
      "        '--static-map', '/com.miHoYo.bh3oversea/StreamingAsb/7_0_0/android/HD/asb/=' + ss + '/tmp/Original/StreamingAsb/7_0_0/android/HD/asb',\n"
      "        '--static-map', '/tmp/Original/StreamingAsb/7_0_0/android/HD/asb/=' + ss + '/tmp/Original/StreamingAsb/7_0_0/android/HD/asb',\n"
      "        '--static-map', '/tmp/com.miHoYo.bh3global/StreamingAsb/7_0_0/android/HD/asb/=' + root + '/files/StreamingAsb/android',\n"
      "        '--static-map', '/com.miHoYo.bh3oversea/StreamingAsb/7_0_0/android/HD/asb/=' + root + '/files/StreamingAsb/android',\n"
      "        '--static-map', '/tmp/Original/StreamingAsb/7_0_0/android/HD/asb/=' + root + '/files/StreamingAsb/android',\n"
      "        '--static-map', '/tmp/Original/StreamingAsb/7_0_0/android/HD/patch/=' + ss + '/tmp/Original/StreamingAsb/7_0_0/android/HD/patch',\n"
      "        '--static-map', '/com.miHoYo.bh3oversea/StreamingAsb/7_0_0/android/HD/patch/=' + ss + '/tmp/Original/StreamingAsb/7_0_0/android/HD/patch',\n"
      "        '--static-map', '/tmp/com.miHoYo.bh3global/StreamingAsb/7_0_0/android/HD/patch/=' + ss + '/tmp/Original/StreamingAsb/7_0_0/android/HD/patch',\n"
      "        '--static-map', '/tmp/com.miHoYo.bh3global/Audio/Android/7_0/0/=' + root + '/files/assets/Audio/GeneratedSoundBanks/Android',\n"
      "        '--static-map', '/com.miHoYo.bh3oversea/Audio/Android/7_0/0/=' + root + '/files/assets/Audio/GeneratedSoundBanks/Android',\n"
      "        '--static-map', '/tmp/Original/Audio/Android/7_0/0/=' + root + '/files/assets/Audio/GeneratedSoundBanks/Android',\n"
      "    ]\n"
      "    import sqlite3 as _nx_sql, threading as _nx_thr\n"
      "    _nx_sql_orig_connect = _nx_sql.connect\n"
      "    _nx_db_cache = {}\n"
      "    _nx_db_cache_lock = _nx_thr.RLock()\n"
      "    class _NxSharedConn:\n"
      "        def __init__(self, conn, lock):\n"
      "            object.__setattr__(self, '_conn', conn)\n"
      "            object.__setattr__(self, '_lock', lock)\n"
      "            object.__setattr__(self, '_entered', 0)\n"
      "            object.__setattr__(self, '_closed', False)\n"
      "        def __getattr__(self, name):\n"
      "            return getattr(self._conn, name)\n"
      "        def __setattr__(self, name, val):\n"
      "            setattr(self._conn, name, val)\n"
      "        def execute(self, *a, **kw):\n"
      "            with self._lock:\n"
      "                return self._conn.execute(*a, **kw)\n"
      "        def executemany(self, *a, **kw):\n"
      "            with self._lock:\n"
      "                return self._conn.executemany(*a, **kw)\n"
      "        def executescript(self, *a, **kw):\n"
      "            with self._lock:\n"
      "                return self._conn.executescript(*a, **kw)\n"
      "        def commit(self):\n"
      "            with self._lock:\n"
      "                return self._conn.commit()\n"
      "        def rollback(self):\n"
      "            with self._lock:\n"
      "                return self._conn.rollback()\n"
      "        def __enter__(self):\n"
      "            self._lock.acquire()\n"
      "            object.__setattr__(self, '_entered', self._entered + 1)\n"
      "            return self\n"
      "        def __exit__(self, exc_type, exc_val, exc_tb):\n"
      "            try:\n"
      "                if exc_type is None:\n"
      "                    self._conn.commit()\n"
      "                else:\n"
      "                    self._conn.rollback()\n"
      "            finally:\n"
      "                object.__setattr__(self, '_entered', max(0, self._entered - 1))\n"
      "                self._lock.release()\n"
      "            return False\n"
      "        def close(self):\n"
      "            if self._closed:\n"
      "                return\n"
      "            object.__setattr__(self, '_closed', True)\n"
      "            while self._entered > 0:\n"
      "                object.__setattr__(self, '_entered', self._entered - 1)\n"
      "                self._lock.release()\n"
      "        def __del__(self):\n"
      "            self.close()\n"
      "    def _nx_connect(database, *a, **kw):\n"
      "        ds = str(database)\n"
      "        if kw.get('uri') or ds == ':memory:' or 'mode=ro' in ds:\n"
      "            return _nx_sql_orig_connect(database, *a, **kw)\n"
      "        with _nx_db_cache_lock:\n"
      "            ent = _nx_db_cache.get(ds)\n"
      "            if ent is None:\n"
      "                kw['check_same_thread'] = False\n"
      "                conn = _nx_sql_orig_connect(database, *a, **kw)\n"
      "                conn.execute('PRAGMA journal_mode=MEMORY')\n"
      "                conn.execute('PRAGMA synchronous=OFF')\n"
      "                conn.execute('PRAGMA temp_store=MEMORY')\n"
      "                lock = _nx_thr.RLock()\n"
      "                ent = (conn, lock)\n"
      "                _nx_db_cache[ds] = ent\n"
      "            return _NxSharedConn(ent[0], ent[1])\n"
      "    _nx_sql.connect = _nx_connect\n"
      "    try:\n"
      "        from server70 import gateway70 as _gw70\n"
      "        _CMD70 = _gw70.CMD\n"
      "        for _req in (\n"
      "            'GetProductListReq', 'GetCardProductInfoReq', 'GetProductRecommendListReq',\n"
      "            'GetContinuousRechargeActivityReq', 'GetVipRewardDataReq', 'GetPrivilegeInfoReq',\n"
      "            'GetWebActivityInfoReq', 'GetScratchTicketReq', 'GetCurrencyExchangeInfoReq',\n"
      "            'GetSecurityPasswordReq', 'GetAdventureStorySweepInfoReq', 'GreedyEndlessTakeRankRewardReq',\n"
      "        ):\n"
      "            _rsp = _req[:-3] + 'Rsp'\n"
      "            if _req in _CMD70 and _rsp in _CMD70:\n"
      "                _gw70.SIMPLE_LOBBY_ACKS.setdefault(_CMD70[_req], (_CMD70[_rsp], {1: 0}))\n"
      "    except Exception as _ack_err:\n"
      "        print('[py/WARN] ack-patch skipped:', repr(_ack_err), flush=True)\n"
      "    from server70.run_server70 import main as s70_main\n"
      "    s70_main()\n"
      "except BaseException as exc:\n"
      "    tb = traceback.format_exc()\n"
      "    lf.write('[py/FATAL] ' + type(exc).__name__ + ': ' + repr(exc) + '\\n')\n"
      "    lf.write(tb + '\\n')\n"
      "    lf.flush()\n"
      "finally:\n"
      "    try:\n"
      "        lf.flush()\n"
      "        lf.close()\n"
      "    except Exception:\n"
      "        pass\n",
      unix_root);

  int rc = g_pRunStr(py_script);
  hf_log_printf("[server70] PyRun_SimpleString returned rc=%d\n", rc);
  hf_log_flush_all();
  hf_gc_unregister_thread(pthread_self());
  return NULL;
}

int bh3_server70_start(void) {
  if (g_srv_started) return 0;
  g_srv_started = 1;

  hf_log_printf("[server70] === Loading embedded Python 3.11 modules on main thread ===\n");
  hf_log_flush_all();

  /* Ensure save/, cache/, logs/ exist via libnx sdmc: paths */
  char save_dir[640], cache_dir[640], log_dir[640];
  hf_root_path(save_dir, sizeof(save_dir), "save");
  hf_root_path(cache_dir, sizeof(cache_dir), "cache");
  hf_root_path(log_dir, sizeof(log_dir), "logs");
  mkdir(save_dir, 0777);
  mkdir(cache_dir, 0777);
  mkdir(log_dir, 0777);

  /* Load Python core runtime + extensions synchronously on main thread to avoid
   * racing g_so_list (so_util.c appends modules before finalization without a mutex). */
  if (load_py_lib(&g_mod_crypto,  "lib/libcrypto_python.so",  "libcrypto_python.so",  1) != 0) return -1;
  if (load_py_lib(&g_mod_ssl,     "lib/libssl_python.so",     "libssl_python.so",     1) != 0) return -1;
  if (load_py_lib(&g_mod_sqlite3, "lib/libsqlite3_python.so", "libsqlite3_python.so", 1) != 0) return -1;
  if (load_py_lib(&g_mod_python,  "lib/libpython3.11.so",     "libpython3.11.so",     1) != 0) return -1;

  g_pDecodeLocale = (FnDecodeLocale)hf_so_symbol(&g_mod_python, "Py_DecodeLocale");
  g_pSetHome      = (FnSetPythonHome)hf_so_symbol(&g_mod_python, "Py_SetPythonHome");
  g_pSetPath      = (FnSetPath)hf_so_symbol(&g_mod_python, "Py_SetPath");
  FnAppendInittab pAppendTab = (FnAppendInittab)hf_so_symbol(&g_mod_python, "PyImport_AppendInittab");
  g_pInitEx       = (FnInitializeEx)hf_so_symbol(&g_mod_python, "Py_InitializeEx");
  g_pRunStr       = (FnRunSimpleString)hf_so_symbol(&g_mod_python, "PyRun_SimpleString");

  if (!g_pDecodeLocale || !g_pSetHome || !g_pSetPath || !pAppendTab || !g_pInitEx || !g_pRunStr) {
    hf_log_printf("[server70/ERR] Missing CPython C API exports!\n");
    hf_log_flush_all();
    return -2;
  }

  int reg_ok = 0;
  for (int i = 0; i < PY_EXT_COUNT; i++) {
    char rel[256], init_sym[96];
    snprintf(rel, sizeof(rel), "%s/%s", kPyExts[i].dir_rel, kPyExts[i].so_file);
    snprintf(init_sym, sizeof(init_sym), "PyInit_%s", kPyExts[i].mod_name);
    if (load_py_lib(&g_mod_exts[i], rel, kPyExts[i].so_file, 1) == 0) {
      void *(*initfn)(void) = (void *(*)(void))hf_so_symbol(&g_mod_exts[i], init_sym);
      if (initfn && pAppendTab(kPyExts[i].mod_name, initfn) == 0) {
        reg_ok++;
      } else {
        hf_log_printf("[server70/WARN] %s missing %s\n", kPyExts[i].so_file, init_sym);
      }
    }
  }
  hf_log_printf("[server70] Registered %d/%d native Python extension modules (main thread)\n",
                reg_ok, PY_EXT_COUNT);
  hf_log_flush_all();

  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 2u * 1024u * 1024u);
  int rc = pthread_create(&g_srv_thr, &attr, bh3_server70_thread, NULL);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    hf_log_printf("[server70/ERR] pthread_create failed rc=%d\n", rc);
    g_srv_started = 0;
    return -3;
  }
  hf_log_printf("[server70] Background thread spawned (stack=2 MB, unix_root=%s)\n", bh3_unix_root());
  hf_log_flush_all();
  return 0;
}

int bh3_server70_is_ready(void) {
  if (g_srv_ready) return 1;
  if (bh3_vloop_is_listening(8081) && bh3_vloop_is_listening(16100)) {
    g_srv_ready = 1;
    return 1;
  }
  return 0;
}

void bh3_server70_shutdown(void) {
  /* Daemon thread exits with process on Horizon OS */
  g_srv_ready = 0;
}
