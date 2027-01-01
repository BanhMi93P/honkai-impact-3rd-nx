/* bh3_unity_boot.c -- Milestone 3 loader & Unity 2017.4.18f1 lifecycle driver.
 * Loads libanort.so (for acf[27] .dynstr helper only, NO init_array),
 * libil2cpp.so (bit-exact XOR 0x70 + acf[27]), libunity.so + companions,
 * runs init_array, invokes JNI_OnLoad, and drives UnityPlayer native lifecycle. */
#include "bh3_unity_boot.h"
#include "android_ndk_shim.h"
#include "apkfs.h"
#include "bh3_vloop.h"
#include "dkgles3/dk_api.h"
#include "hf_config.h"
#include "hf_log.h"
#include "hf_root.h"
#include "libc_shim.h"
#include "nx_clocks.h"
#include "so_util.h"

#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

static uint8_t g_bh3_main_tls[HF_BIONIC_TLS_SIZE] __attribute__((aligned(16)));

static HfSoModule g_mod_anort;
static HfSoModule g_mod_il2cpp;
static HfSoModule g_mod_unity;
static HfSoModule g_mod_ulua;
static HfSoModule g_mod_tersafe2;
static HfSoModule g_mod_asset;
static HfSoModule g_mod_mhycrypto;
static HfSoModule g_mod_astro;
static HfSoModule g_mod_enet;
static HfSoModule g_mod_wwise;
static HfSoModule g_mod_cri;
static HfSoModule g_mod_vpx;

/* Captured UnityPlayer native methods (from RegisterNatives in JNI_OnLoad) */
typedef void    (*FnInitJni)(void *env, void *thiz, void *ctx);
typedef void    (*FnRecreateGfx)(void *env, void *thiz, int idx, void *surface);
typedef uint8_t (*FnRender)(void *env, void *thiz);
typedef void    (*FnVoid)(void *env, void *thiz);
typedef uint8_t (*FnBool)(void *env, void *thiz);
typedef void    (*FnFocus)(void *env, void *thiz, uint8_t focused);
typedef void    (*FnInitWebReq)(void *env, void *thiz, void *webreq_cls);
typedef void    (*FnSendMsg)(void *env, void *cls, void *obj, void *method, void *msg);
typedef uint8_t (*FnInjectEvent)(void *env, void *thiz, void *event);

static struct {
  FnInitJni     initJni;
  FnRecreateGfx recreateGfx;
  FnRender      render;
  FnVoid        resume;
  FnBool        pause;
  FnFocus       focusChanged;
  FnVoid        done;
  FnVoid        lowMemory;
  FnInitWebReq  initWebRequest;
  FnSendMsg     sendMessage;
  FnInjectEvent injectEvent;
  int           started;
} g_up;

/* Captured UnityWebRequest native callbacks (from nativeInitWebRequest -> RegisterNatives) */
typedef void    (*FnWrHeader)(void *env, void *cls, int64_t ptr, void *key, void *val);
typedef int32_t (*FnWrUpload)(void *env, void *cls, int64_t ptr, void *bytebuf);
typedef void    (*FnWrContentLen)(void *env, void *cls, int64_t ptr, int32_t len);
typedef uint8_t (*FnWrDownload)(void *env, void *cls, int64_t ptr, void *bytebuf, int32_t len);
typedef void    (*FnWrRespCode)(void *env, void *cls, int64_t ptr, int32_t code);
typedef void    (*FnWrError)(void *env, void *cls, int64_t ptr, int32_t code, void *msg);

static struct {
  FnWrHeader     headerCallback;
  FnWrUpload     uploadCallback;
  FnWrContentLen contentLengthCallback;
  FnWrDownload   downloadCallback;
  FnWrRespCode   responseCodeCallback;
  FnWrError      errorCallback;
  int            captured;
} g_wr;

typedef void *(*FnJniBridgeInvoke)(void *env, void *cls, int64_t ptr, void *iface_cls, void *method, void *args);
static FnJniBridgeInvoke g_jnibridge_invoke = NULL;

/* ---- Tracing + functional JNIEnv / JavaVM for Unity 2017.4.18f1 ---- */
typedef union {
  uint8_t  z;
  int8_t   b;
  uint16_t c;
  int16_t  s;
  int32_t  i;
  int64_t  j;
  float    f;
  double   d;
  void    *l;
} Bh3JValue;

typedef struct {
  char cls[128];
  char name[96];
  char sig[160];
} Bh3JniId;

typedef struct Bh3HdrList {
  char keys[32][64];
  char vals[32][256];
  int  cnt;
} Bh3HdrList;

typedef struct Bh3JniObj {
  uint32_t magic;
  char kind[96];
  char str[512];
  void *arr_data;
  int32_t arr_len;
  int32_t arr_elem_sz;
  struct Bh3JniObj **obj_arr;
  uint16_t *u16_str;
  int32_t u16_len;
  int64_t native_ptr;
  int32_t int_val;
  struct Bh3JniObj *aux_obj;
  FILE *stream_fp;
  int64_t stream_size;
  int64_t stream_pos;
  void *buf_ptr;
  int64_t buf_cap;
  Bh3HdrList *hdrs;
  char url[512];
  char method[16];
} Bh3JniObj;

typedef struct {
  int32_t action;
  int32_t source;
  int32_t device_id;
  int32_t pointer_count;
  int64_t event_time_ms;
  int64_t down_time_ms;
  int32_t pointer_id[10];
  float   x[10];
  float   y[10];
} Bh3MotionEvent;

#define BH3_JOBJ_MAGIC 0x4248334Au

/* Unix-rooted paths for Unity/managed code (no "sdmc:" prefix so Path.Combine won't break). */
static const char *kManagedFiles = "/switch/Honkai-Impact-3rd-nx/files";
static const char *kManagedApk   = "/switch/Honkai-Impact-3rd-nx/base.apk";
static const char *kNativeLibDir = "/data/app/com.miHoYo.bh3global/lib/arm64";
static const char *kPkgName      = "com.miHoYo.bh3global";

static Bh3JniObj g_dummy_obj   = { BH3_JOBJ_MAGIC, "java/lang/Object", "" };
static Bh3JniObj g_dummy_cls   = { BH3_JOBJ_MAGIC, "java/lang/Class", "" };
static Bh3JniObj g_unity_cls   = { BH3_JOBJ_MAGIC, "com/unity3d/player/UnityPlayer", "" };
static Bh3JniObj g_unity_obj   = { BH3_JOBJ_MAGIC, "com/unity3d/player/UnityPlayer", "" };
static Bh3JniObj g_webreq_cls  = { BH3_JOBJ_MAGIC, "com/unity3d/player/UnityWebRequest", "" };
static Bh3JniObj g_ctx_obj     = { BH3_JOBJ_MAGIC, "com/miHoYo/overridenativeactivity/OverrideNativeActivity", "" };
static Bh3JniObj g_surface_obj = { BH3_JOBJ_MAGIC, "android/view/Surface", "" };
static Bh3JniObj g_asset_obj   = { BH3_JOBJ_MAGIC, "android/content/res/AssetManager", "" };
static Bh3JniObj g_files_obj   = { BH3_JOBJ_MAGIC, "java/io/File", "/switch/Honkai-Impact-3rd-nx/files" };
static Bh3JniObj g_cache_obj   = { BH3_JOBJ_MAGIC, "java/io/File", "/switch/Honkai-Impact-3rd-nx/cache" };
static Bh3JniObj g_appinfo_obj = { BH3_JOBJ_MAGIC, "android/content/pm/ApplicationInfo", "" };
static Bh3JniObj g_pm_obj      = { BH3_JOBJ_MAGIC, "android/content/pm/PackageManager", "" };
static Bh3JniObj g_pkginfo_obj = { BH3_JOBJ_MAGIC, "android/content/pm/PackageInfo", "" };
static Bh3JniObj g_wm_obj      = { BH3_JOBJ_MAGIC, "android/view/WindowManager", "" };
static Bh3JniObj g_disp_obj    = { BH3_JOBJ_MAGIC, "android/view/Display", "" };
static Bh3JniObj g_dm_obj      = { BH3_JOBJ_MAGIC, "android/util/DisplayMetrics", "" };
static Bh3JniObj g_cfg_obj     = { BH3_JOBJ_MAGIC, "android/content/res/Configuration", "" };
static Bh3JniObj g_res_obj     = { BH3_JOBJ_MAGIC, "android/content/res/Resources", "" };
static Bh3JniObj g_looper_obj  = { BH3_JOBJ_MAGIC, "android/os/Looper", "" };
static Bh3JniObj g_choreographer_obj = { BH3_JOBJ_MAGIC, "android/view/Choreographer", "" };
static Bh3JniObj g_locale_obj  = { BH3_JOBJ_MAGIC, "java/util/Locale", "en_US" };
static Bh3JniObj g_prefs_obj   = { BH3_JOBJ_MAGIC, "android/content/SharedPreferences", "" };
static Bh3JniObj g_editor_obj  = { BH3_JOBJ_MAGIC, "android/content/SharedPreferences$Editor", "" };
static Bh3JniObj g_classloader_obj = { BH3_JOBJ_MAGIC, "java/lang/ClassLoader", "" };
static Bh3JniObj g_abi_arm64_str   = { BH3_JOBJ_MAGIC, "java/lang/String", "arm64-v8a" };
static Bh3JniObj *g_supported_abis_items[1] = { &g_abi_arm64_str };
static Bh3JniObj g_supported_abis_arr = {
  BH3_JOBJ_MAGIC, "[Ljava/lang/String;", "", NULL, 1, (int32_t)sizeof(void *), g_supported_abis_items, NULL, 0
};

static void *bh3_jni_env_table[236];
static void *g_bh3_env_ptr = bh3_jni_env_table;
static void *bh3_jvm_table[8];
static void *g_bh3_jvm_ptr = bh3_jvm_table;

/* ---- Slot-tagged unimplemented JNI tracers (first 60 logged) ---- */
static __attribute__((noinline)) int64_t jni_unimpl_hit(int slot, void *ra) {
  static int s_ulog = 0;
  if (s_ulog++ < 60) {
    hf_log_printf("[jni/UNIMPL] slot=%d ra=%p\n", slot, ra);
  }
  return 0;
}

#define DEF_JNI_U(n) static int64_t jni_u_##n(void) { return jni_unimpl_hit(n, __builtin_return_address(0)); }
#define DEF_JNI_U10(b) \
  DEF_JNI_U(b##0) DEF_JNI_U(b##1) DEF_JNI_U(b##2) DEF_JNI_U(b##3) DEF_JNI_U(b##4) \
  DEF_JNI_U(b##5) DEF_JNI_U(b##6) DEF_JNI_U(b##7) DEF_JNI_U(b##8) DEF_JNI_U(b##9)

DEF_JNI_U(0) DEF_JNI_U(1) DEF_JNI_U(2) DEF_JNI_U(3) DEF_JNI_U(4)
DEF_JNI_U(5) DEF_JNI_U(6) DEF_JNI_U(7) DEF_JNI_U(8) DEF_JNI_U(9)
DEF_JNI_U10(1)  DEF_JNI_U10(2)  DEF_JNI_U10(3)  DEF_JNI_U10(4)  DEF_JNI_U10(5)
DEF_JNI_U10(6)  DEF_JNI_U10(7)  DEF_JNI_U10(8)  DEF_JNI_U10(9)  DEF_JNI_U10(10)
DEF_JNI_U10(11) DEF_JNI_U10(12) DEF_JNI_U10(13) DEF_JNI_U10(14) DEF_JNI_U10(15)
DEF_JNI_U10(16) DEF_JNI_U10(17) DEF_JNI_U10(18) DEF_JNI_U10(19) DEF_JNI_U10(20)
DEF_JNI_U10(21) DEF_JNI_U10(22)
DEF_JNI_U(230) DEF_JNI_U(231) DEF_JNI_U(232) DEF_JNI_U(233) DEF_JNI_U(234) DEF_JNI_U(235)

#define REG_JNI_U(n) bh3_jni_env_table[n] = (void *)jni_u_##n;
#define REG_JNI_U10(b) \
  REG_JNI_U(b##0) REG_JNI_U(b##1) REG_JNI_U(b##2) REG_JNI_U(b##3) REG_JNI_U(b##4) \
  REG_JNI_U(b##5) REG_JNI_U(b##6) REG_JNI_U(b##7) REG_JNI_U(b##8) REG_JNI_U(b##9)

static Bh3JniObj *bh3_make_str(const char *s) {
  Bh3JniObj *o = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
  if (!o) return &g_dummy_obj;
  o->magic = BH3_JOBJ_MAGIC;
  snprintf(o->kind, sizeof(o->kind), "java/lang/String");
  snprintf(o->str, sizeof(o->str), "%s", s ? s : "");
  return o;
}

static Bh3JniObj *bh3_make_str_len(const char *s, int32_t len) {
  Bh3JniObj *o = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
  if (!o) return &g_dummy_obj;
  o->magic = BH3_JOBJ_MAGIC;
  snprintf(o->kind, sizeof(o->kind), "java/lang/String");
  if (s && len > 0) {
    size_t cp = (size_t)len;
    if (cp >= sizeof(o->str)) cp = sizeof(o->str) - 1;
    memcpy(o->str, s, cp);
    o->str[cp] = '\0';
  }
  return o;
}

static Bh3JniObj *bh3_make_obj(const char *kind) {
  Bh3JniObj *o = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
  if (!o) return &g_dummy_obj;
  o->magic = BH3_JOBJ_MAGIC;
  snprintf(o->kind, sizeof(o->kind), "%s", kind ? kind : "java/lang/Object");
  return o;
}

static int32_t jni_GetVersion(void *env) { (void)env; return 0x00010006; }

static int32_t jni_GetJavaVM(void *env, void **pvm) {
  (void)env;
  if (pvm) *pvm = &g_bh3_jvm_ptr;
  if (g_hf_cfg.log_jni) hf_log_printf("[jni] GetJavaVM() -> %p\n", (void *)&g_bh3_jvm_ptr);
  return 0;
}

static pthread_mutex_t g_cls_mtx = PTHREAD_MUTEX_INITIALIZER;
static Bh3JniObj *g_cls_pool[256];
static int g_cls_pool_cnt = 0;

static void *jni_FindClass(void *env, const char *name) {
  (void)env;
  static int s_log = 0;
  if (g_hf_cfg.log_jni && s_log++ < 400) hf_log_printf("[jni] FindClass('%s')\n", name ? name : "?");
  if (name && strstr(name, "UnityPlayer")) return &g_unity_cls;
  if (name && strcmp(name, "java/util/Locale") == 0) return &g_locale_obj;
  if (name && strncmp(name, "android/media/MediaCodec", 24) == 0) {
    if (g_hf_cfg.log_jni) hf_log_printf("[jni] FindClass('%s') -> NULL (SW codec fallback)\n", name);
    return NULL;
  }
  const char *cname = name ? name : "java/lang/Class";
  pthread_mutex_lock(&g_cls_mtx);
  for (int i = 0; i < g_cls_pool_cnt; i++) {
    if (strcmp(g_cls_pool[i]->kind, cname) == 0) {
      Bh3JniObj *hit = g_cls_pool[i];
      pthread_mutex_unlock(&g_cls_mtx);
      return hit;
    }
  }
  Bh3JniObj *cls = bh3_make_obj(cname);
  if (cls != &g_dummy_obj &&
      g_cls_pool_cnt < (int)(sizeof(g_cls_pool) / sizeof(g_cls_pool[0]))) {
    g_cls_pool[g_cls_pool_cnt++] = cls;
  }
  pthread_mutex_unlock(&g_cls_mtx);
  return cls;
}

static void *jni_FromReflectedMethod(void *env, void *method) {
  (void)env;
  if (method) return method;
  Bh3JniId *id = (Bh3JniId *)calloc(1, sizeof(Bh3JniId));
  if (id) {
    snprintf(id->cls, sizeof(id->cls), "java/lang/Object");
    snprintf(id->name, sizeof(id->name), "reflected");
    snprintf(id->sig, sizeof(id->sig), "()V");
  }
  return id;
}
static void *jni_FromReflectedField(void *env, void *field) {
  return jni_FromReflectedMethod(env, field);
}
static void *jni_ToReflectedMethod(void *env, void *cls, void *mid, uint8_t isStatic) {
  (void)env; (void)cls; (void)isStatic;
  return mid ? mid : bh3_make_obj("java/lang/reflect/Method");
}
static void *jni_ToReflectedField(void *env, void *cls, void *fid, uint8_t isStatic) {
  (void)env; (void)cls; (void)isStatic;
  return fid ? fid : bh3_make_obj("java/lang/reflect/Field");
}

static void *jni_GetSuperclass(void *env, void *cls) {
  (void)env; (void)cls;
  return &g_dummy_cls;
}

static uint8_t jni_IsAssignableFrom(void *env, void *sub, void *sup) {
  (void)env; (void)sub; (void)sup;
  return 1;
}

static int32_t jni_Throw(void *env, void *obj) { (void)env; (void)obj; return 0; }
static int32_t jni_ThrowNew(void *env, void *cls, const char *msg) {
  (void)env;
  Bh3JniObj *co = (Bh3JniObj *)cls;
  hf_log_printf("[jni/THROW] %s: %s\n",
                (co && co->magic == BH3_JOBJ_MAGIC) ? co->kind : "?",
                msg ? msg : "");
  return 0;
}

static void *jni_GetObjectClass(void *env, void *obj) {
  Bh3JniObj *o = (Bh3JniObj *)obj;
  if (o && o->magic == BH3_JOBJ_MAGIC) return jni_FindClass(env, o->kind);
  return &g_dummy_cls;
}

static int32_t jni_RegisterNatives(void *env, void *cls, const void *methods, int32_t n) {
  (void)env;
  Bh3JniObj *co = (Bh3JniObj *)cls;
  const char *cname = (co && co->magic == BH3_JOBJ_MAGIC) ? co->kind : "?";
  struct { const char *name; const char *sig; void *fn; } const *m = methods;
  hf_log_printf("[jni] RegisterNatives('%s', count=%d):\n", cname, (int)n);
  int is_up = (strstr(cname, "UnityPlayer") != NULL);
  int is_jb = (strstr(cname, "JNIBridge") != NULL);
  int is_wr = (strstr(cname, "UnityWebRequest") != NULL);
  for (int i = 0; i < n && m; i++) {
    hf_log_printf("  [%2d] %s %s -> %p\n", i,
                  m[i].name ? m[i].name : "?",
                  m[i].sig ? m[i].sig : "?",
                  m[i].fn);
    if (is_up && m[i].name && m[i].fn) {
      if (strcmp(m[i].name, "initJni") == 0) g_up.initJni = (FnInitJni)m[i].fn;
      else if (strcmp(m[i].name, "nativeRecreateGfxState") == 0) g_up.recreateGfx = (FnRecreateGfx)m[i].fn;
      else if (strcmp(m[i].name, "nativeRender") == 0) g_up.render = (FnRender)m[i].fn;
      else if (strcmp(m[i].name, "nativeResume") == 0) g_up.resume = (FnVoid)m[i].fn;
      else if (strcmp(m[i].name, "nativePause") == 0) g_up.pause = (FnBool)m[i].fn;
      else if (strcmp(m[i].name, "nativeFocusChanged") == 0) g_up.focusChanged = (FnFocus)m[i].fn;
      else if (strcmp(m[i].name, "nativeDone") == 0) g_up.done = (FnVoid)m[i].fn;
      else if (strcmp(m[i].name, "nativeLowMemory") == 0) g_up.lowMemory = (FnVoid)m[i].fn;
      else if (strcmp(m[i].name, "nativeInitWebRequest") == 0) g_up.initWebRequest = (FnInitWebReq)m[i].fn;
      else if (strcmp(m[i].name, "nativeUnitySendMessage") == 0) g_up.sendMessage = (FnSendMsg)m[i].fn;
      else if (strcmp(m[i].name, "nativeInjectEvent") == 0) g_up.injectEvent = (FnInjectEvent)m[i].fn;
    } else if (is_jb && m[i].name && m[i].fn && strcmp(m[i].name, "invoke") == 0) {
      g_jnibridge_invoke = (FnJniBridgeInvoke)m[i].fn;
    } else if (is_wr && m[i].name && m[i].fn) {
      if (strcmp(m[i].name, "headerCallback") == 0) g_wr.headerCallback = (FnWrHeader)m[i].fn;
      else if (strcmp(m[i].name, "uploadCallback") == 0) g_wr.uploadCallback = (FnWrUpload)m[i].fn;
      else if (strcmp(m[i].name, "contentLengthCallback") == 0) g_wr.contentLengthCallback = (FnWrContentLen)m[i].fn;
      else if (strcmp(m[i].name, "downloadCallback") == 0) g_wr.downloadCallback = (FnWrDownload)m[i].fn;
      else if (strcmp(m[i].name, "responseCodeCallback") == 0) g_wr.responseCodeCallback = (FnWrRespCode)m[i].fn;
      else if (strcmp(m[i].name, "errorCallback") == 0) g_wr.errorCallback = (FnWrError)m[i].fn;
      g_wr.captured = (g_wr.headerCallback && g_wr.uploadCallback && g_wr.contentLengthCallback &&
                       g_wr.downloadCallback && g_wr.responseCodeCallback && g_wr.errorCallback);
    }
  }
  return 0;
}

static pthread_mutex_t g_jni_id_mtx = PTHREAD_MUTEX_INITIALIZER;
static Bh3JniId g_jni_id_pool[512];
static int g_jni_id_cnt = 0;

static Bh3JniId *jni_intern_id(const char *cls, const char *name, const char *sig) {
  const char *c = cls ? cls : "?";
  const char *n = name ? name : "?";
  const char *s = sig ? sig : "?";
  pthread_mutex_lock(&g_jni_id_mtx);
  for (int i = 0; i < g_jni_id_cnt; i++) {
    if (strcmp(g_jni_id_pool[i].cls, c) == 0 &&
        strcmp(g_jni_id_pool[i].name, n) == 0 &&
        strcmp(g_jni_id_pool[i].sig, s) == 0) {
      pthread_mutex_unlock(&g_jni_id_mtx);
      return &g_jni_id_pool[i];
    }
  }
  Bh3JniId *id = NULL;
  if (g_jni_id_cnt < (int)(sizeof(g_jni_id_pool) / sizeof(g_jni_id_pool[0]))) {
    id = &g_jni_id_pool[g_jni_id_cnt++];
  } else {
    id = (Bh3JniId *)calloc(1, sizeof(Bh3JniId));
  }
  if (id) {
    snprintf(id->cls, sizeof(id->cls), "%s", c);
    snprintf(id->name, sizeof(id->name), "%s", n);
    snprintf(id->sig, sizeof(id->sig), "%s", s);
  }
  pthread_mutex_unlock(&g_jni_id_mtx);
  return id;
}

static void *jni_GetMethodID(void *env, void *cls, const char *name, const char *sig) {
  (void)env;
  Bh3JniObj *co = (Bh3JniObj *)cls;
  const char *cname = (co && co->magic == BH3_JOBJ_MAGIC) ? co->kind : "?";
  Bh3JniId *id = jni_intern_id(cname, name, sig);
  static int s_mlog = 0;
  if (g_hf_cfg.log_jni && s_mlog++ < 400) {
    hf_log_printf("[jni] GetMethodID('%s', '%s', '%s')\n",
                  id ? id->cls : "?", name ? name : "?", sig ? sig : "?");
  }
  return id;
}

/* ---- Persistent SharedPreferences (PlayerPrefs) store ---- */
#define BH3_PREF_MAX 256
typedef struct {
  int used;
  int type; /* 1=str, 2=int */
  char key[192];
  char sval[512];
  int32_t ival;
} Bh3PrefEnt;

static pthread_mutex_t g_pref_mtx = PTHREAD_MUTEX_INITIALIZER;
static Bh3PrefEnt g_prefs[BH3_PREF_MAX];
static int g_pref_loaded = 0;

static void pref_unescape(const char *in, char *out, size_t cap) {
  size_t o = 0;
  for (size_t i = 0; in[i] && o + 1 < cap; i++) {
    if (in[i] == '\\' && in[i + 1]) {
      i++;
      if (in[i] == 'n') out[o++] = '\n';
      else if (in[i] == 'r') out[o++] = '\r';
      else if (in[i] == 't') out[o++] = '\t';
      else out[o++] = in[i];
    } else {
      out[o++] = in[i];
    }
  }
  out[o] = '\0';
}

static void pref_write_escaped(FILE *fp, const char *s) {
  for (; s && *s; s++) {
    if (*s == '\\') fputs("\\\\", fp);
    else if (*s == '\t') fputs("\\t", fp);
    else if (*s == '\n') fputs("\\n", fp);
    else if (*s == '\r') fputs("\\r", fp);
    else fputc(*s, fp);
  }
}

volatile int g_bh3_in_combat_hud = 0;

static void pref_seed_default_str_locked(const char *key, const char *val) {
  for (int i = 0; i < BH3_PREF_MAX; i++) {
    if (g_prefs[i].used && strcmp(g_prefs[i].key, key) == 0) return;
  }
  for (int i = 0; i < BH3_PREF_MAX; i++) {
    if (!g_prefs[i].used) {
      g_prefs[i].used = 1;
      g_prefs[i].type = 1;
      snprintf(g_prefs[i].key, sizeof(g_prefs[i].key), "%s", key);
      snprintf(g_prefs[i].sval, sizeof(g_prefs[i].sval), "%s", val);
      return;
    }
  }
}

static void pref_seed_default_int_locked(const char *key, int32_t val) {
  for (int i = 0; i < BH3_PREF_MAX; i++) {
    if (g_prefs[i].used && strcmp(g_prefs[i].key, key) == 0) return;
  }
  for (int i = 0; i < BH3_PREF_MAX; i++) {
    if (!g_prefs[i].used) {
      g_prefs[i].used = 1;
      g_prefs[i].type = 2;
      snprintf(g_prefs[i].key, sizeof(g_prefs[i].key), "%s", key);
      g_prefs[i].ival = val;
      return;
    }
  }
}

static void pref_load_once_locked(void) {
  if (g_pref_loaded) return;
  g_pref_loaded = 1;
  char path[640];
  int loaded = 0;
  if (hf_root_path(path, sizeof(path), "save/playerprefs.tsv") == 0) {
    FILE *fp = fopen(path, "r");
    if (fp) {
      char line[1024];
      while (fgets(line, sizeof(line), fp)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (l < 3 || line[1] != '\t') continue;
        char kind = line[0];
        char *t1 = strchr(line + 2, '\t');
        if (!t1) continue;
        *t1 = '\0';
        const char *raw_k = line + 2;
        const char *raw_v = t1 + 1;
        int slot = -1;
        for (int i = 0; i < BH3_PREF_MAX; i++) {
          if (!g_prefs[i].used) { slot = i; break; }
        }
        if (slot < 0) break;
        g_prefs[slot].used = 1;
        pref_unescape(raw_k, g_prefs[slot].key, sizeof(g_prefs[slot].key));
        if (kind == 'S') {
          g_prefs[slot].type = 1;
          pref_unescape(raw_v, g_prefs[slot].sval, sizeof(g_prefs[slot].sval));
          loaded++;
        } else if (kind == 'I') {
          g_prefs[slot].type = 2;
          g_prefs[slot].ival = (int32_t)strtol(raw_v, NULL, 10);
          loaded++;
        } else {
          g_prefs[slot].used = 0;
        }
      }
      fclose(fp);
      if (loaded > 0) hf_log_printf("[jni/prefs] Loaded %d entries from %s\n", loaded, path);
    }
  }
  /* Seed default Video settings matching user images 1-3 (only if not yet saved) */
  pref_seed_default_str_locked(
      "GENERAL_DATA_V2_PersonalGraphicsSettingV2",
      "{\"ResolutionQuality\":\"Middle\",\"ShadowLevel\":\"MIDDLE\","
      "\"TargetFrameRateForInLevel\":60,\"TargetFrameRateForOthers\":60,"
      "\"ReflectionQuality\":\"LOW\",\"UseDynamicBone\":true,"
      "\"UsePostFX\":true,\"PostFXGrade\":\"HIGH\",\"UseHDR\":true,"
      "\"UseFXAA\":true,\"UseDistortion\":true,"
      "\"GlobalIllumination\":\"LOW\",\"AmbientOcclusion\":\"LOW\","
      "\"VolumetricLight\":\"MIDDLE\",\"LodGrade\":\"MIDDLE\",\"IsEcoMode\":false}");
  pref_seed_default_int_locked("GENERAL_DATA_V2_GraphicsGrade", 6);
  pref_seed_default_int_locked("GENERAL_DATA_V2_IsConvertedFromPersonalGraphicsSetting", 1);
}

static void pref_save_disk(void) {
  char path[640];
  if (hf_root_path(path, sizeof(path), "save/playerprefs.tsv") != 0) return;
  pthread_mutex_lock(&g_pref_mtx);
  pref_load_once_locked();
  FILE *fp = fopen(path, "w");
  if (fp) {
    for (int i = 0; i < BH3_PREF_MAX; i++) {
      if (!g_prefs[i].used) continue;
      if (g_prefs[i].type == 1) {
        fputs("S\t", fp);
        pref_write_escaped(fp, g_prefs[i].key);
        fputc('\t', fp);
        pref_write_escaped(fp, g_prefs[i].sval);
        fputc('\n', fp);
      } else if (g_prefs[i].type == 2) {
        fputs("I\t", fp);
        pref_write_escaped(fp, g_prefs[i].key);
        fprintf(fp, "\t%d\n", (int)g_prefs[i].ival);
      }
    }
    fclose(fp);
  }
  pthread_mutex_unlock(&g_pref_mtx);
}

static void pref_set_str(const char *key, const char *val) {
  if (!key || !key[0]) return;
  pthread_mutex_lock(&g_pref_mtx);
  pref_load_once_locked();
  int slot = -1;
  for (int i = 0; i < BH3_PREF_MAX; i++) {
    if (g_prefs[i].used && strcmp(g_prefs[i].key, key) == 0) { slot = i; break; }
    if (!g_prefs[i].used && slot < 0) slot = i;
  }
  if (slot >= 0) {
    g_prefs[slot].used = 1;
    g_prefs[slot].type = 1;
    snprintf(g_prefs[slot].key, sizeof(g_prefs[slot].key), "%s", key);
    snprintf(g_prefs[slot].sval, sizeof(g_prefs[slot].sval), "%s", val ? val : "");
  }
  pthread_mutex_unlock(&g_pref_mtx);
  if (strstr(key, "PlayerSpeedTimeCurrentKeyName") && val && val[0] && !strstr(val, "InLevel")) {
    g_bh3_in_combat_hud = 0;
  }
  static int s_plog = 0;
  if (strstr(key, "PersonalGraphics")) {
    hf_log_printf("[jni/prefs] putString('%s', '%.512s')\n", key, val ? val : "");
  } else if (s_plog++ < 40) {
    hf_log_printf("[jni/prefs] putString('%s', '%.80s')\n", key, val ? val : "");
  }
}

static void pref_set_int(const char *key, int32_t val) {
  if (!key || !key[0]) return;
  pthread_mutex_lock(&g_pref_mtx);
  pref_load_once_locked();
  int slot = -1;
  for (int i = 0; i < BH3_PREF_MAX; i++) {
    if (g_prefs[i].used && strcmp(g_prefs[i].key, key) == 0) { slot = i; break; }
    if (!g_prefs[i].used && slot < 0) slot = i;
  }
  if (slot >= 0) {
    g_prefs[slot].used = 1;
    g_prefs[slot].type = 2;
    snprintf(g_prefs[slot].key, sizeof(g_prefs[slot].key), "%s", key);
    g_prefs[slot].ival = val;
  }
  pthread_mutex_unlock(&g_pref_mtx);
  static int s_pilog = 0;
  if (s_pilog++ < 40) hf_log_printf("[jni/prefs] putInt('%s', %d)\n", key, (int)val);
}

static int pref_get_str(const char *key, const char *def, char *out, size_t cap) {
  int hit = 0;
  pthread_mutex_lock(&g_pref_mtx);
  pref_load_once_locked();
  if (key && key[0]) {
    for (int i = 0; i < BH3_PREF_MAX; i++) {
      if (g_prefs[i].used && g_prefs[i].type == 1 && strcmp(g_prefs[i].key, key) == 0) {
        snprintf(out, cap, "%s", g_prefs[i].sval);
        hit = 1;
        break;
      }
    }
  }
  pthread_mutex_unlock(&g_pref_mtx);
  if (!hit) snprintf(out, cap, "%s", def ? def : "");
  return hit;
}

static int32_t pref_get_int(const char *key, int32_t def) {
  int32_t ret = def;
  pthread_mutex_lock(&g_pref_mtx);
  pref_load_once_locked();
  if (key && key[0]) {
    for (int i = 0; i < BH3_PREF_MAX; i++) {
      if (g_prefs[i].used && g_prefs[i].type == 2 && strcmp(g_prefs[i].key, key) == 0) {
        ret = g_prefs[i].ival;
        break;
      }
    }
  }
  pthread_mutex_unlock(&g_pref_mtx);
  return ret;
}

static uint8_t pref_contains(const char *key) {
  uint8_t hit = 0;
  pthread_mutex_lock(&g_pref_mtx);
  pref_load_once_locked();
  if (key && key[0]) {
    for (int i = 0; i < BH3_PREF_MAX; i++) {
      if (g_prefs[i].used && strcmp(g_prefs[i].key, key) == 0) { hit = 1; break; }
    }
  }
  pthread_mutex_unlock(&g_pref_mtx);
  return hit;
}

static int bh3_asset_to_fs_path(const char *name, char *out, size_t cap) {
  if (!name || !name[0] || !out || cap == 0) return 0;
  struct stat st;
  if (strncmp(name, "sdmc:", 5) == 0) {
    snprintf(out, cap, "%s", name);
    return stat(out, &st) == 0;
  }
  if (strncmp(name, "/switch/", 8) == 0) {
    snprintf(out, cap, "sdmc:%s", name);
    return stat(out, &st) == 0;
  }
  const char *rel = (name[0] == '/') ? name + 1 : name;
  char sub[640];
  snprintf(sub, sizeof(sub), "files/%s", rel);
  if (hf_root_path(out, cap, sub) == 0 && stat(out, &st) == 0) return 1;
  if (hf_root_path(out, cap, rel) == 0 && stat(out, &st) == 0) return 1;
  return 0;
}

/* ---- Background HandlerThread message queue ---- */
#define BH3_HQ_CAP 32
static pthread_mutex_t g_hq_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_hq_cv  = PTHREAD_COND_INITIALIZER;
static Bh3JniObj *g_hq_msgs[BH3_HQ_CAP];
static int g_hq_head = 0, g_hq_tail = 0, g_hq_count = 0;
static Bh3JniObj *g_choreo_cb = NULL;
static Bh3JniObj g_doframe_long = { BH3_JOBJ_MAGIC, "java/lang/Long", "" };
static Bh3JniObj *g_doframe_items[1] = { &g_doframe_long };
static Bh3JniObj g_doframe_args = {
  BH3_JOBJ_MAGIC, "[Ljava/lang/Object;", "", NULL, 1, (int32_t)sizeof(void *), g_doframe_items, NULL, 0
};
static int g_hq_started = 0, g_hq_stop = 0;
static pthread_t g_hq_thr;
static uint8_t g_hq_tls[HF_BIONIC_TLS_SIZE] __attribute__((aligned(16)));

static void *bh3_handler_thread_fn(void *arg);

static void bh3_hq_ensure_started_locked(void) {
  if (!g_hq_started) {
    g_hq_started = 1;
    pthread_create(&g_hq_thr, NULL, bh3_handler_thread_fn, NULL);
  }
}

static void *bh3_handler_thread_fn(void *arg) {
  (void)arg;
  hf_install_bionic_tls(g_hq_tls);
  hf_gc_register_thread(pthread_self());
  hf_log_printf("[jni/handler] HandlerThread started\n");
  uint32_t doframe_cnt = 0;
  void *choreo_cls = NULL;
  void *choreo_mid = NULL;
  for (;;) {
    pthread_mutex_lock(&g_hq_mtx);
    while (g_hq_count == 0 && g_choreo_cb == NULL && !g_hq_stop) {
      HfGcParkFrame pf;
      HF_GC_PARK_ENTER(pf);
      pthread_cond_wait(&g_hq_cv, &g_hq_mtx);
      HF_GC_PARK_EXIT_MTX(pf, &g_hq_mtx);
    }
    if (g_hq_stop && g_hq_count == 0) {
      pthread_mutex_unlock(&g_hq_mtx);
      break;
    }
    if (g_hq_count > 0) {
      Bh3JniObj *msg = g_hq_msgs[g_hq_head];
      g_hq_head = (g_hq_head + 1) % BH3_HQ_CAP;
      g_hq_count--;
      pthread_mutex_unlock(&g_hq_mtx);

      if (!msg || msg->magic != BH3_JOBJ_MAGIC) continue;
      Bh3JniObj *handler = msg->aux_obj;
      Bh3JniObj *cb = (handler && handler->magic == BH3_JOBJ_MAGIC) ? handler->aux_obj : NULL;
      if (cb && cb->magic == BH3_JOBJ_MAGIC && cb->native_ptr && g_jnibridge_invoke) {
        void *cls = jni_FindClass(&g_bh3_env_ptr, "android/os/Handler$Callback");
        void *mid = jni_GetMethodID(&g_bh3_env_ptr, cls, "handleMessage", "(Landroid/os/Message;)Z");
        Bh3JniObj *args_arr = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
        if (args_arr) {
          args_arr->magic = BH3_JOBJ_MAGIC;
          snprintf(args_arr->kind, sizeof(args_arr->kind), "[Ljava/lang/Object;");
          args_arr->arr_len = 1;
          args_arr->arr_elem_sz = (int32_t)sizeof(void *);
          args_arr->obj_arr = (Bh3JniObj **)calloc(1, sizeof(Bh3JniObj *));
          if (args_arr->obj_arr) args_arr->obj_arr[0] = msg;
        }
        hf_log_printf("[jni/handler] dispatch handleMessage(what=%d) ptr=0x%llx\n",
                      (int)msg->int_val, (unsigned long long)cb->native_ptr);
        hf_log_flush_all();
        g_jnibridge_invoke(&g_bh3_env_ptr, &g_dummy_cls, cb->native_ptr, cls, mid, args_arr);
      } else {
        hf_log_printf("[jni/handler] drop msg what=%d (handler=%p cb=%p ptr=0x%llx invoke=%p)\n",
                      (int)msg->int_val, (void *)handler, (void *)cb,
                      (unsigned long long)(cb ? cb->native_ptr : 0),
                      (void *)g_jnibridge_invoke);
      }
      continue;
    }
    Bh3JniObj *cb = g_choreo_cb;
    g_choreo_cb = NULL;
    pthread_mutex_unlock(&g_hq_mtx);

    if (cb && cb->magic == BH3_JOBJ_MAGIC && cb->native_ptr && g_jnibridge_invoke) {
      HfGcParkFrame pf;
      HF_GC_PARK_ENTER(pf);
      svcSleepThread(16666667ULL);
      HF_GC_PARK_EXIT(pf);
      if (g_hq_stop) break;
      int64_t ns = (int64_t)armTicksToNs(armGetSystemTick());
      g_doframe_long.native_ptr = ns;
      if (!choreo_cls) {
        choreo_cls = jni_FindClass(&g_bh3_env_ptr, "android/view/Choreographer$FrameCallback");
        choreo_mid = jni_GetMethodID(&g_bh3_env_ptr, choreo_cls, "doFrame", "(J)V");
      }
      doframe_cnt++;
      if (doframe_cnt <= 3) {
        hf_log_printf("[jni/choreo] doFrame #%u ns=%lld ptr=0x%llx\n",
                      (unsigned)doframe_cnt, (long long)ns, (unsigned long long)cb->native_ptr);
        hf_log_flush_all();
      }
      g_jnibridge_invoke(&g_bh3_env_ptr, &g_dummy_cls, cb->native_ptr, choreo_cls, choreo_mid, &g_doframe_args);
    }
  }
  hf_gc_unregister_thread(pthread_self());
  return NULL;
}

static void bh3_hq_enqueue(Bh3JniObj *msg) {
  if (!msg || msg->magic != BH3_JOBJ_MAGIC) return;
  pthread_mutex_lock(&g_hq_mtx);
  bh3_hq_ensure_started_locked();
  if (g_hq_count < BH3_HQ_CAP) {
    g_hq_msgs[g_hq_tail] = msg;
    g_hq_tail = (g_hq_tail + 1) % BH3_HQ_CAP;
    g_hq_count++;
    pthread_cond_signal(&g_hq_cv);
  } else {
    hf_log_printf("[jni/handler] queue full, drop what=%d\n", (int)msg->int_val);
  }
  pthread_mutex_unlock(&g_hq_mtx);
}

static void *jni_GetStaticMethodID(void *env, void *cls, const char *name, const char *sig) {
  return jni_GetMethodID(env, cls, name, sig);
}

static void *jni_GetFieldID(void *env, void *cls, const char *name, const char *sig) {
  return jni_GetMethodID(env, cls, name, sig);
}

static void *jni_NewGlobalRef(void *env, void *obj) { (void)env; return obj; }
static void  jni_DeleteGlobalRef(void *env, void *obj) { (void)env; (void)obj; }
static void  jni_DeleteLocalRef(void *env, void *obj) { (void)env; (void)obj; }
static void *jni_NewLocalRef(void *env, void *obj) { (void)env; return obj; }
static void *jni_NewWeakGlobalRef(void *env, void *obj) { (void)env; return obj; }
static void  jni_DeleteWeakGlobalRef(void *env, void *obj) { (void)env; (void)obj; }
static uint8_t jni_IsSameObject(void *env, void *a, void *b) { (void)env; return a == b ? 1 : 0; }
static uint8_t jni_IsInstanceOf(void *env, void *a, void *c) {
  (void)env;
  Bh3JniObj *ao = (Bh3JniObj *)a;
  Bh3JniObj *co = (Bh3JniObj *)c;
  if (ao && ao->magic == BH3_JOBJ_MAGIC && co && co->magic == BH3_JOBJ_MAGIC) {
    if (strcmp(co->kind, "android/view/MotionEvent") == 0 ||
        strcmp(co->kind, "android/view/KeyEvent") == 0) {
      return (strcmp(ao->kind, co->kind) == 0) ? 1 : 0;
    }
    if (strcmp(co->kind, "android/view/InputEvent") == 0) {
      return (strcmp(ao->kind, "android/view/MotionEvent") == 0 ||
              strcmp(ao->kind, "android/view/KeyEvent") == 0) ? 1 : 0;
    }
  }
  return 1;
}
static int32_t jni_PushLocalFrame(void *env, int32_t cap) { (void)env; (void)cap; return 0; }
static void *jni_PopLocalFrame(void *env, void *res) { (void)env; return res; }
static int32_t jni_EnsureLocalCapacity(void *env, int32_t cap) { (void)env; (void)cap; return 0; }
static int32_t jni_GetObjectRefType(void *env, void *obj) { (void)env; (void)obj; return 1; }
static uint8_t jni_ExceptionCheck(void *env) { (void)env; return 0; }
static void *jni_ExceptionOccurred(void *env) { (void)env; return NULL; }
static void  jni_ExceptionClear(void *env) { (void)env; }
static void  jni_ExceptionDescribe(void *env) { (void)env; }

static void *jni_NewStringUTF(void *env, const char *s) { (void)env; return bh3_make_str(s); }
static const char *jni_GetStringUTFChars(void *env, void *str, uint8_t *isCopy) {
  (void)env;
  if (isCopy) *isCopy = 0;
  Bh3JniObj *o = (Bh3JniObj *)str;
  return (o && o->magic == BH3_JOBJ_MAGIC) ? o->str : "";
}
static void jni_ReleaseStringUTFChars(void *env, void *str, const char *chars) {
  (void)env; (void)str; (void)chars;
}
static int32_t jni_GetStringUTFLength(void *env, void *str) {
  return (int32_t)strlen(jni_GetStringUTFChars(env, str, NULL));
}
static int32_t jni_GetStringLength(void *env, void *str) {
  return jni_GetStringUTFLength(env, str);
}
static const uint16_t *jni_GetStringChars(void *env, void *str, uint8_t *isCopy) {
  (void)env;
  if (isCopy) *isCopy = 0;
  Bh3JniObj *o = (Bh3JniObj *)str;
  if (!o || o->magic != BH3_JOBJ_MAGIC) {
    static const uint16_t s_empty = 0;
    return &s_empty;
  }
  if (!o->u16_str) {
    size_t n = strlen(o->str);
    o->u16_str = (uint16_t *)calloc(n + 1, sizeof(uint16_t));
    if (o->u16_str) {
      for (size_t i = 0; i < n; i++) o->u16_str[i] = (uint8_t)o->str[i];
      o->u16_len = (int32_t)n;
    }
  }
  return o->u16_str ? o->u16_str : (const uint16_t *)"\0\0";
}
static void jni_ReleaseStringChars(void *env, void *str, const uint16_t *chars) {
  (void)env; (void)str; (void)chars;
}
static void jni_GetStringRegion(void *env, void *str, int32_t start, int32_t len, uint16_t *buf) {
  const uint16_t *u = jni_GetStringChars(env, str, NULL);
  int32_t total = jni_GetStringLength(env, str);
  if (!buf || len <= 0) return;
  for (int32_t i = 0; i < len; i++) {
    int32_t idx = start + i;
    buf[i] = (idx >= 0 && idx < total) ? u[idx] : 0;
  }
}
static void jni_GetStringUTFRegion(void *env, void *str, int32_t start, int32_t len, char *buf) {
  const char *s = jni_GetStringUTFChars(env, str, NULL);
  int32_t total = (int32_t)strlen(s);
  if (!buf || len <= 0) return;
  if (start < 0) start = 0;
  int32_t copy = (start < total) ? (total - start) : 0;
  if (copy > len) copy = len;
  if (copy > 0) memcpy(buf, s + start, (size_t)copy);
  buf[copy] = '\0';
}
static const uint16_t *jni_GetStringCritical(void *env, void *str, uint8_t *isCopy) {
  return jni_GetStringChars(env, str, isCopy);
}
static void jni_ReleaseStringCritical(void *env, void *str, const uint16_t *chars) {
  (void)env; (void)str; (void)chars;
}

/* ---- Array helpers ---- */
static int32_t jni_GetArrayLength(void *env, void *arr) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  return (o && o->magic == BH3_JOBJ_MAGIC) ? o->arr_len : 0;
}
static void *jni_NewByteArray(void *env, int32_t len) {
  (void)env;
  if (len < 0) len = 0;
  Bh3JniObj *o = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
  if (!o) return &g_dummy_obj;
  o->magic = BH3_JOBJ_MAGIC;
  snprintf(o->kind, sizeof(o->kind), "[B");
  o->arr_len = len;
  o->arr_elem_sz = 1;
  o->arr_data = calloc(1, (size_t)(len > 0 ? len : 1));
  return o;
}
static void *jni_GetByteArrayElements(void *env, void *arr, uint8_t *isCopy) {
  (void)env;
  if (isCopy) *isCopy = 0;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (o && o->magic == BH3_JOBJ_MAGIC && o->arr_data) return o->arr_data;
  static uint8_t s_empty[64];
  return s_empty;
}
static void jni_ReleaseByteArrayElements(void *env, void *arr, void *elems, int32_t mode) {
  (void)env; (void)arr; (void)elems; (void)mode;
}
static void jni_GetByteArrayRegion(void *env, void *arr, int32_t start, int32_t len, void *buf) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (!buf || len <= 0) return;
  if (o && o->magic == BH3_JOBJ_MAGIC && o->arr_data && start >= 0 && start + len <= o->arr_len)
    memcpy(buf, (uint8_t *)o->arr_data + start, (size_t)len);
  else
    memset(buf, 0, (size_t)len);
}
static void jni_SetByteArrayRegion(void *env, void *arr, int32_t start, int32_t len, const void *buf) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (!buf || len <= 0 || !o || o->magic != BH3_JOBJ_MAGIC || !o->arr_data) return;
  if (start >= 0 && start + len <= o->arr_len)
    memcpy((uint8_t *)o->arr_data + start, buf, (size_t)len);
}
static void *jni_NewIntArray(void *env, int32_t len) {
  (void)env;
  if (len < 0) len = 0;
  Bh3JniObj *o = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
  if (!o) return &g_dummy_obj;
  o->magic = BH3_JOBJ_MAGIC;
  snprintf(o->kind, sizeof(o->kind), "[I");
  o->arr_len = len;
  o->arr_elem_sz = 4;
  o->arr_data = calloc((size_t)(len > 0 ? len : 1), sizeof(int32_t));
  return o;
}
static void *jni_GetIntArrayElements(void *env, void *arr, uint8_t *isCopy) {
  return jni_GetByteArrayElements(env, arr, isCopy);
}
static void jni_ReleaseIntArrayElements(void *env, void *arr, void *elems, int32_t mode) {
  (void)env; (void)arr; (void)elems; (void)mode;
}
static void jni_GetIntArrayRegion(void *env, void *arr, int32_t start, int32_t len, int32_t *buf) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (!buf || len <= 0) return;
  if (o && o->magic == BH3_JOBJ_MAGIC && o->arr_data && start >= 0 && start + len <= o->arr_len)
    memcpy(buf, (int32_t *)o->arr_data + start, (size_t)len * sizeof(int32_t));
  else
    memset(buf, 0, (size_t)len * sizeof(int32_t));
}
static void jni_SetIntArrayRegion(void *env, void *arr, int32_t start, int32_t len, const int32_t *buf) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (!buf || len <= 0 || !o || o->magic != BH3_JOBJ_MAGIC || !o->arr_data) return;
  if (start >= 0 && start + len <= o->arr_len)
    memcpy((int32_t *)o->arr_data + start, buf, (size_t)len * sizeof(int32_t));
}
static void *jni_NewObjectArray(void *env, int32_t len, void *cls, void *init) {
  (void)env; (void)cls;
  if (len < 0) len = 0;
  Bh3JniObj *o = (Bh3JniObj *)calloc(1, sizeof(Bh3JniObj));
  if (!o) return &g_dummy_obj;
  o->magic = BH3_JOBJ_MAGIC;
  snprintf(o->kind, sizeof(o->kind), "[Ljava/lang/Object;");
  o->arr_len = len;
  o->arr_elem_sz = (int32_t)sizeof(void *);
  o->obj_arr = (Bh3JniObj **)calloc((size_t)(len > 0 ? len : 1), sizeof(Bh3JniObj *));
  if (o->obj_arr && init) {
    for (int32_t i = 0; i < len; i++) o->obj_arr[i] = (Bh3JniObj *)init;
  }
  return o;
}
static void *jni_GetObjectArrayElement(void *env, void *arr, int32_t idx) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (o && o->magic == BH3_JOBJ_MAGIC && o->obj_arr && idx >= 0 && idx < o->arr_len)
    return o->obj_arr[idx];
  return NULL;
}
static void jni_SetObjectArrayElement(void *env, void *arr, int32_t idx, void *val) {
  (void)env;
  Bh3JniObj *o = (Bh3JniObj *)arr;
  if (o && o->magic == BH3_JOBJ_MAGIC && o->obj_arr && idx >= 0 && idx < o->arr_len)
    o->obj_arr[idx] = (Bh3JniObj *)val;
}
static void *jni_GetPrimitiveArrayCritical(void *env, void *arr, uint8_t *isCopy) {
  return jni_GetByteArrayElements(env, arr, isCopy);
}
static void jni_ReleasePrimitiveArrayCritical(void *env, void *arr, void *carray, int32_t mode) {
  (void)env; (void)arr; (void)carray; (void)mode;
}

/* ---- Object creation (AllocObject / NewObject / V / A) ---- */
static void *jni_AllocObject(void *env, void *cls) {
  (void)env;
  Bh3JniObj *co = (Bh3JniObj *)cls;
  const char *cname = (co && co->magic == BH3_JOBJ_MAGIC) ? co->kind : "java/lang/Object";
  if (strstr(cname, "DisplayMetrics")) return &g_dm_obj;
  return bh3_make_obj(cname);
}

static void *jni_NewDirectByteBuffer(void *env, void *addr, int64_t cap) {
  (void)env;
  Bh3JniObj *bb = bh3_make_obj("java/nio/DirectByteBuffer");
  bb->buf_ptr = addr;
  bb->buf_cap = cap;
  return bb;
}
static void *jni_GetDirectBufferAddress(void *env, void *buf) {
  (void)env;
  Bh3JniObj *bo = (Bh3JniObj *)buf;
  if (bo && bo->magic == BH3_JOBJ_MAGIC) return bo->buf_ptr;
  return NULL;
}
static int64_t jni_GetDirectBufferCapacity(void *env, void *buf) {
  (void)env;
  Bh3JniObj *bo = (Bh3JniObj *)buf;
  if (bo && bo->magic == BH3_JOBJ_MAGIC) return bo->buf_cap;
  return -1;
}

static void *construct_object(void *cls, Bh3JniId *id, void *arg0, void *arg1) {
  Bh3JniObj *co = (Bh3JniObj *)cls;
  const char *cname = (co && co->magic == BH3_JOBJ_MAGIC) ? co->kind : (id ? id->cls : "java/lang/Object");
  const char *sig = id ? id->sig : "";
  static int s_nlog = 0;
  if (g_hf_cfg.log_jni && s_nlog++ < 400) hf_log_printf("[jni] NewObject('%s', '%s')\n", cname, sig);

  if (strcmp(cname, "java/lang/String") == 0) {
    if (arg0) {
      Bh3JniObj *ao = (Bh3JniObj *)arg0;
      if (ao->magic == BH3_JOBJ_MAGIC) {
        if (strstr(sig, "([B") && ao->arr_data) {
          return bh3_make_str_len((const char *)ao->arr_data, ao->arr_len);
        }
        if (strstr(sig, "(Ljava/lang/String;)")) {
          return bh3_make_str(ao->str);
        }
      }
    }
    return bh3_make_str("");
  }
  if (strcmp(cname, "java/util/Scanner") == 0) {
    Bh3JniObj *sc = bh3_make_obj("java/util/Scanner");
    if (arg0) {
      Bh3JniObj *is = (Bh3JniObj *)arg0;
      if (is->magic == BH3_JOBJ_MAGIC) {
        if (is->stream_fp) {
          size_t got = fread(sc->str, 1, sizeof(sc->str) - 1, is->stream_fp);
          sc->str[got] = '\0';
          is->stream_pos += (int64_t)got;
        } else if (is->str[0]) {
          snprintf(sc->str, sizeof(sc->str), "%s", is->str);
        }
      }
    }
    return sc;
  }
  if (strstr(cname, "android/os/Handler") && strstr(sig, "Handler$Callback")) {
    Bh3JniObj *h = bh3_make_obj("android/os/Handler");
    h->aux_obj = (Bh3JniObj *)arg1;
    hf_log_printf("[jni/handler] new Handler(looper=%p, cb=%p ptr=0x%llx)\n",
                  arg0, arg1,
                  (unsigned long long)((arg1 && ((Bh3JniObj *)arg1)->magic == BH3_JOBJ_MAGIC)
                                       ? ((Bh3JniObj *)arg1)->native_ptr : 0));
    return h;
  }
  if (strstr(cname, "DisplayMetrics")) return &g_dm_obj;
  if (strstr(cname, "HashMap") || strstr(cname, "Map")) {
    Bh3JniObj *m = bh3_make_obj("java/util/HashMap");
    m->hdrs = (Bh3HdrList *)calloc(1, sizeof(Bh3HdrList));
    return m;
  }
  return bh3_make_obj(cname);
}

static void *construct_webreq(int64_t ptr, void *s1, void *map_obj, void *s2, int32_t redir) {
  Bh3JniObj *wr = bh3_make_obj("com/unity3d/player/UnityWebRequest");
  wr->native_ptr = ptr;
  wr->int_val = redir;
  const char *c1 = (s1 && ((Bh3JniObj *)s1)->magic == BH3_JOBJ_MAGIC) ? ((Bh3JniObj *)s1)->str : "";
  const char *c2 = (s2 && ((Bh3JniObj *)s2)->magic == BH3_JOBJ_MAGIC) ? ((Bh3JniObj *)s2)->str : "";
  const char *url = "";
  const char *method = "GET";
  if (strncmp(c1, "http", 4) == 0) {
    url = c1;
    method = (c2 && c2[0]) ? c2 : "GET";
  } else if (strncmp(c2, "http", 4) == 0) {
    url = c2;
    method = (c1 && c1[0]) ? c1 : "GET";
  } else {
    url = c2[0] ? c2 : c1;
    method = c2[0] ? (c1[0] ? c1 : "GET") : "GET";
  }
  snprintf(wr->url, sizeof(wr->url), "%s", url);
  snprintf(wr->method, sizeof(wr->method), "%s", method);
  Bh3JniObj *mo = (Bh3JniObj *)map_obj;
  if (mo && mo->magic == BH3_JOBJ_MAGIC && mo->hdrs) {
    wr->hdrs = (Bh3HdrList *)calloc(1, sizeof(Bh3HdrList));
    if (wr->hdrs) *wr->hdrs = *mo->hdrs;
  }
  if (strstr(wr->url, "appsflyer-report") || strstr(wr->url, "client-report")) {
    static int s_tel_log = 0;
    if (s_tel_log++ < 5) {
      hf_log_printf("[web] new UnityWebRequest(ptr=0x%llx, s1='%s', s2='%s', hdrs=%d, redir=%d) -> %s %s\n",
                    (unsigned long long)ptr, c1, c2,
                    wr->hdrs ? wr->hdrs->cnt : 0, (int)redir, wr->method, wr->url);
    }
  } else {
    hf_log_printf("[web] new UnityWebRequest(ptr=0x%llx, s1='%s', s2='%s', hdrs=%d, redir=%d) -> %s %s\n",
                  (unsigned long long)ptr, c1, c2,
                  wr->hdrs ? wr->hdrs->cnt : 0, (int)redir, wr->method, wr->url);
  }
  return wr;
}

static void *jni_NewObject(void *env, void *cls, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  if (id && (strstr(id->cls, "UnityWebRequest") || strstr(id->sig, "Ljava/util/Map;"))) {
    va_list ap;
    va_start(ap, mid);
    int64_t ptr = va_arg(ap, int64_t);
    void *s1 = va_arg(ap, void *);
    void *mp = va_arg(ap, void *);
    void *s2 = va_arg(ap, void *);
    int32_t rd = va_arg(ap, int32_t);
    va_end(ap);
    return construct_webreq(ptr, s1, mp, s2, rd);
  }
  void *arg0 = NULL, *arg1 = NULL;
  if (id && (strstr(id->sig, "([B") || strstr(id->sig, "(Ljava/lang/String;)") ||
             strstr(id->sig, "(Ljava/io/InputStream;") || strstr(id->sig, "Handler$Callback"))) {
    va_list ap;
    va_start(ap, mid);
    arg0 = va_arg(ap, void *);
    if (strstr(id->sig, "Handler$Callback")) arg1 = va_arg(ap, void *);
    va_end(ap);
  }
  return construct_object(cls, id, arg0, arg1);
}
static void *jni_NewObjectV(void *env, void *cls, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  if (id && (strstr(id->cls, "UnityWebRequest") || strstr(id->sig, "Ljava/util/Map;"))) {
    va_list cp;
    va_copy(cp, ap);
    int64_t ptr = va_arg(cp, int64_t);
    void *s1 = va_arg(cp, void *);
    void *mp = va_arg(cp, void *);
    void *s2 = va_arg(cp, void *);
    int32_t rd = va_arg(cp, int32_t);
    va_end(cp);
    return construct_webreq(ptr, s1, mp, s2, rd);
  }
  void *arg0 = NULL, *arg1 = NULL;
  if (id && (strstr(id->sig, "([B") || strstr(id->sig, "(Ljava/lang/String;)") ||
             strstr(id->sig, "(Ljava/io/InputStream;") || strstr(id->sig, "Handler$Callback"))) {
    va_list cp;
    va_copy(cp, ap);
    arg0 = va_arg(cp, void *);
    if (strstr(id->sig, "Handler$Callback")) arg1 = va_arg(cp, void *);
    va_end(cp);
  }
  return construct_object(cls, id, arg0, arg1);
}
static void *jni_NewObjectA(void *env, void *cls, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  if (args && id && (strstr(id->cls, "UnityWebRequest") || strstr(id->sig, "Ljava/util/Map;"))) {
    return construct_webreq(args[0].j, args[1].l, args[2].l, args[3].l, args[4].i);
  }
  void *arg0 = NULL, *arg1 = NULL;
  if (args && id && (strstr(id->sig, "([B") || strstr(id->sig, "(Ljava/lang/String;)") ||
                     strstr(id->sig, "(Ljava/io/InputStream;") || strstr(id->sig, "Handler$Callback"))) {
    arg0 = args[0].l;
    if (strstr(id->sig, "Handler$Callback")) arg1 = args[1].l;
  }
  return construct_object(cls, id, arg0, arg1);
}

/* ---- Method dispatch ---- */
static void *make_bytes_from_str(const char *s) {
  const char *p = s ? s : "";
  int32_t len = (int32_t)strlen(p);
  Bh3JniObj *arr = (Bh3JniObj *)jni_NewByteArray(NULL, len);
  if (arr && arr->arr_data && len > 0) memcpy(arr->arr_data, p, (size_t)len);
  return arr;
}

static void *bh3_combo_invoke_return(const char *func, const char *param);

static void *dispatch_obj_call(void *obj, Bh3JniId *id, int is_static,
                               void *arg0, void *arg1, void *arg2,
                               int64_t a0_j, int32_t a0_i) {
  (void)arg0;
  const char *nm = id ? id->name : "?";
  static int s_clog = 0;
  if (g_hf_cfg.log_jni && s_clog++ < 400) {
    hf_log_printf("[jni] %s('%s.%s' %s)\n",
                  is_static ? "CallStaticObj" : "CallObj",
                  id ? id->cls : "?", nm, id ? id->sig : "?");
  }
  if (strcmp(nm, "newInterfaceProxy") == 0) {
    Bh3JniObj *p = bh3_make_obj("bitter/jnibridge/JNIBridge$Proxy");
    p->native_ptr = a0_j;
    hf_log_printf("[jni/proxy] newInterfaceProxy(ptr=0x%llx) -> %p\n",
                  (unsigned long long)a0_j, (void *)p);
    return p;
  }
  if (strcmp(nm, "obtainMessage") == 0) {
    Bh3JniObj *m = bh3_make_obj("android/os/Message");
    m->int_val = (id && strstr(id->sig, "(I)")) ? a0_i : 0;
    m->aux_obj = (Bh3JniObj *)obj;
    hf_log_printf("[jni/handler] obtainMessage(what=%d) target=%p -> %p\n",
                  (int)m->int_val, obj, (void *)m);
    return m;
  }
  if (strcmp(nm, "getInstance") == 0 && id && strstr(id->cls, "Choreographer")) {
    hf_log_printf("[jni/handler] Choreographer.getInstance() -> %p\n", (void *)&g_choreographer_obj);
    return &g_choreographer_obj;
  }
  if (strcmp(nm, "getInstance") == 0 && id && strstr(id->cls, "FirebaseInstanceId")) {
    return bh3_make_obj("com/google/firebase/iid/FirebaseInstanceId");
  }
  if (id && strstr(id->cls, "MotionEvent") && strcmp(nm, "obtain") == 0) {
    Bh3JniObj *src = (Bh3JniObj *)arg0;
    Bh3JniObj *clone = bh3_make_obj("android/view/MotionEvent");
    if (clone && clone != &g_dummy_obj) {
      Bh3MotionEvent *cev = (Bh3MotionEvent *)calloc(1, sizeof(Bh3MotionEvent));
      if (cev && src && src->magic == BH3_JOBJ_MAGIC && src->buf_ptr) {
        memcpy(cev, src->buf_ptr, sizeof(*cev));
      }
      clone->buf_ptr = cev;
    }
    return clone;
  }
  if (strcmp(nm, "getToken") == 0) {
    return bh3_make_str("nx-fcm-token-001");
  }
  if (strcmp(nm, "getProperty") == 0 && id && strstr(id->cls, "AudioManager")) {
    Bh3JniObj *ko = (Bh3JniObj *)arg0;
    const char *k = (ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "";
    if (strstr(k, "SAMPLE_RATE")) return bh3_make_str("48000");
    return bh3_make_str("512");
  }
  if (strcmp(nm, "getBytes") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    return make_bytes_from_str((bo && bo->magic == BH3_JOBJ_MAGIC) ? bo->str : "");
  }
  if (strcmp(nm, "getDefault") == 0 && id && strstr(id->cls, "Locale")) return &g_locale_obj;
  if (strcmp(nm, "getLanguage") == 0) return bh3_make_str("en");
  if (strcmp(nm, "getCountry") == 0) return bh3_make_str("US");
  if (strcmp(nm, "getSharedPreferences") == 0) return &g_prefs_obj;
  if (strcmp(nm, "edit") == 0) return &g_editor_obj;
  if (strcmp(nm, "putString") == 0) {
    Bh3JniObj *ko = (Bh3JniObj *)arg0;
    Bh3JniObj *vo = (Bh3JniObj *)arg1;
    pref_set_str((ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "",
                 (vo && vo->magic == BH3_JOBJ_MAGIC) ? vo->str : "");
    return &g_editor_obj;
  }
  if (strcmp(nm, "putInt") == 0) {
    Bh3JniObj *ko = (Bh3JniObj *)arg0;
    pref_set_int((ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "", a0_i);
    return &g_editor_obj;
  }
  if (strcmp(nm, "putFloat") == 0 || strcmp(nm, "putLong") == 0 ||
      strcmp(nm, "putBoolean") == 0 || strcmp(nm, "remove") == 0 ||
      strcmp(nm, "clear") == 0) {
    return &g_editor_obj;
  }
  if (strcmp(nm, "getString") == 0) {
    if (id && strstr(id->cls, "Settings$Secure")) {
      return bh3_make_str("nx-android-id-001");
    }
    Bh3JniObj *ko = (Bh3JniObj *)arg0;
    Bh3JniObj *def = (Bh3JniObj *)arg1;
    const char *key = (ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "";
    const char *dval = (def && def->magic == BH3_JOBJ_MAGIC && strcmp(def->kind, "java/lang/String") == 0)
                         ? def->str : "";
    char out[512];
    pref_get_str(key, dval, out, sizeof(out));
    return bh3_make_str(out);
  }
  if (strcmp(nm, "getClass") == 0) return jni_GetObjectClass(NULL, obj);
  if (strcmp(nm, "getName") == 0 && id && strstr(id->cls, "Class")) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    char buf[128];
    const char *src = (bo && bo->magic == BH3_JOBJ_MAGIC) ? bo->kind : "java.lang.Object";
    size_t i = 0;
    for (; src[i] && i + 1 < sizeof(buf); i++) buf[i] = (src[i] == '/') ? '.' : src[i];
    buf[i] = '\0';
    return bh3_make_str(buf);
  }
  if (strcmp(nm, "getComponentType") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    if (bo && bo->magic == BH3_JOBJ_MAGIC && bo->kind[0] == '[')
      return jni_FindClass(NULL, "java/lang/String");
    return NULL;
  }
  if (strcmp(nm, "getPackageName") == 0) return bh3_make_str(kPkgName);
  if (strcmp(nm, "getPackageCodePath") == 0 || strcmp(nm, "getPackageResourcePath") == 0)
    return bh3_make_str(kManagedApk);
  if (strcmp(nm, "getFilesDir") == 0 || strcmp(nm, "getExternalFilesDir") == 0 ||
      strcmp(nm, "getObbDir") == 0) return &g_files_obj;
  if (strcmp(nm, "getCacheDir") == 0 || strcmp(nm, "getExternalCacheDir") == 0)
    return &g_cache_obj;
  if (strcmp(nm, "getAbsolutePath") == 0 || strcmp(nm, "getPath") == 0 ||
      strcmp(nm, "getCanonicalPath") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    return bh3_make_str((bo && bo->magic == BH3_JOBJ_MAGIC && bo->str[0]) ? bo->str : kManagedFiles);
  }
  if (id && strstr(id->cls, "AssetManager") && strcmp(nm, "open") == 0) {
    Bh3JniObj *an = (Bh3JniObj *)arg0;
    const char *name = (an && an->magic == BH3_JOBJ_MAGIC) ? an->str : "";
    char arel[512];
    const char *rel = (name[0] == '/') ? name + 1 : name;
    if (strncmp(rel, "assets/", 7) == 0) snprintf(arel, sizeof(arel), "%s", rel);
    else snprintf(arel, sizeof(arel), "assets/%s", rel);
    uint64_t aoff = 0, asz = 0;
    FILE *fp = (apkfs_ready() && apkfs_lookup(arel, &aoff, &asz)) ? apkfs_fopen(arel) : NULL;
    if (fp) {
      Bh3JniObj *is = bh3_make_obj("java/io/InputStream");
      is->stream_fp = fp;
      is->stream_size = (int64_t)asz;
      is->stream_pos = 0;
      hf_log_printf("[jni/io] AssetManager.open('%s') -> %lld B (stream)\n", name, (long long)asz);
      return is;
    }
    char fpath[640];
    struct stat fst;
    if (bh3_asset_to_fs_path(name, fpath, sizeof(fpath)) &&
        stat(fpath, &fst) == 0 && S_ISREG(fst.st_mode)) {
      FILE *ffp = fopen(fpath, "rb");
      if (ffp) {
        Bh3JniObj *is = bh3_make_obj("java/io/InputStream");
        is->stream_fp = ffp;
        is->stream_size = (int64_t)fst.st_size;
        is->stream_pos = 0;
        hf_log_printf("[jni/io] AssetManager.open('%s') -> %lld B (fs)\n", name, (long long)fst.st_size);
        return is;
      }
    }
    hf_log_printf("[jni/io] AssetManager.open('%s') -> MISSING\n", name);
    return NULL;
  }
  if (id && strstr(id->cls, "AssetManager") && strcmp(nm, "list") == 0) {
    Bh3JniObj *an = (Bh3JniObj *)arg0;
    const char *name = (an && an->magic == BH3_JOBJ_MAGIC) ? an->str : "";
    char arel[512];
    const char *rel = (name[0] == '/') ? name + 1 : name;
    if (strncmp(rel, "assets/", 7) == 0) snprintf(arel, sizeof(arel), "%s", rel);
    else snprintf(arel, sizeof(arel), "assets/%s", rel);
    static char s_dir_names[1024][128];
    int cnt = apkfs_ready() ? apkfs_list_dir(arel, s_dir_names, 1024) : 0;
    int from_fs = 0;
    if (cnt == 0 && name[0]) {
      char dpath[640];
      if (bh3_asset_to_fs_path(name, dpath, sizeof(dpath))) {
        DIR *dp = opendir(dpath);
        if (dp) {
          from_fs = 1;
          struct dirent *de;
          while ((de = readdir(dp)) != NULL && cnt < 1024) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            snprintf(s_dir_names[cnt++], sizeof(s_dir_names[0]), "%s", de->d_name);
          }
          closedir(dp);
        }
      }
    }
    Bh3JniObj *arr = (Bh3JniObj *)jni_NewObjectArray(NULL, cnt, NULL, NULL);
    if (arr && arr != &g_dummy_obj) snprintf(arr->kind, sizeof(arr->kind), "[Ljava/lang/String;");
    for (int i = 0; i < cnt && arr && arr->obj_arr; i++) {
      arr->obj_arr[i] = bh3_make_str(s_dir_names[i]);
    }
    hf_log_printf("[jni/io] AssetManager.list('%s') -> %d entries (fs=%d)\n", name, cnt, from_fs);
    return arr;
  }
  if (id && strstr(id->cls, "Array") && strcmp(nm, "get") == 0) {
    Bh3JniObj *ao = (Bh3JniObj *)arg0;
    if (ao && ao->magic == BH3_JOBJ_MAGIC && ao->obj_arr && a0_i >= 0 && a0_i < ao->arr_len)
      return ao->obj_arr[a0_i];
    return NULL;
  }
  if (id && strstr(id->cls, "Scanner")) {
    Bh3JniObj *sc = (Bh3JniObj *)obj;
    if (strcmp(nm, "useDelimiter") == 0) return obj;
    if (strcmp(nm, "next") == 0) {
      const char *txt = (sc && sc->magic == BH3_JOBJ_MAGIC) ? sc->str : "";
      hf_log_printf("[jni/io] Scanner.next() -> %zu B\n", strlen(txt));
      return bh3_make_str(txt);
    }
  }
  if (id && strstr(id->cls, "ReflectionHelper")) {
    if (strcmp(nm, "getMethodID") == 0 || strcmp(nm, "getConstructorID") == 0 ||
        strcmp(nm, "getFieldID") == 0) {
      Bh3JniObj *co = (Bh3JniObj *)arg0;
      Bh3JniObj *no = (Bh3JniObj *)arg1;
      Bh3JniObj *so = (Bh3JniObj *)arg2;
      const char *rc = (co && co->magic == BH3_JOBJ_MAGIC) ? co->kind : "java/lang/Object";
      const char *rn = (no && no->magic == BH3_JOBJ_MAGIC && no->str[0]) ? no->str : nm;
      const char *rs = (so && so->magic == BH3_JOBJ_MAGIC && so->str[0]) ? so->str : "()V";
      Bh3JniId *rid = jni_intern_id(rc, rn, rs);
      if (rid && g_hf_cfg.log_jni) {
        hf_log_printf("[jni/refl] %s('%s', '%s', '%s')\n", nm, rid->cls, rid->name, rid->sig);
      }
      return rid;
    }
    if (strcmp(nm, "newProxyInstance") == 0) return bh3_make_obj("java/lang/reflect/Proxy");
  }
  if (strcmp(nm, "forName") == 0) {
    Bh3JniObj *so = (Bh3JniObj *)arg0;
    const char *cn = (so && so->magic == BH3_JOBJ_MAGIC && so->str[0]) ? so->str : "java/lang/Object";
    if (g_hf_cfg.log_jni) hf_log_printf("[jni/refl] Class.forName('%s')\n", cn);
    return jni_FindClass(NULL, cn);
  }
  if (id && strstr(id->cls, "android/net/Uri") &&
      (strcmp(nm, "encode") == 0 || strcmp(nm, "decode") == 0)) {
    Bh3JniObj *so = (Bh3JniObj *)arg0;
    return bh3_make_str((so && so->magic == BH3_JOBJ_MAGIC) ? so->str : "");
  }
  if (strcmp(nm, "setTitle") == 0 || strcmp(nm, "setMessage") == 0) {
    Bh3JniObj *ao = (Bh3JniObj *)arg0;
    hf_log_printf("[jni/DIALOG] %s: '%s'\n", nm,
                  (ao && ao->magic == BH3_JOBJ_MAGIC) ? ao->str : "?");
    return obj;
  }
  if (strcmp(nm, "getAssets") == 0) return &g_asset_obj;
  if (strcmp(nm, "getApplicationInfo") == 0) return &g_appinfo_obj;
  if (strcmp(nm, "getPackageManager") == 0) return &g_pm_obj;
  if (strcmp(nm, "getPackageInfo") == 0) return &g_pkginfo_obj;
  if (strcmp(nm, "getWindowManager") == 0) return &g_wm_obj;
  if (strcmp(nm, "getWindow") == 0) return &g_wm_obj;
  if (strcmp(nm, "getAttributes") == 0) return bh3_make_obj("android/view/WindowManager$LayoutParams");
  if (strcmp(nm, "getDecorView") == 0) return &g_surface_obj;
  if (strcmp(nm, "getContentResolver") == 0) return bh3_make_obj("android/content/ContentResolver");
  if (strcmp(nm, "getDir") == 0) return &g_files_obj;
  if (strcmp(nm, "getIntent") == 0) return bh3_make_obj("android/content/Intent");
  if (strcmp(nm, "getStringExtra") == 0) return bh3_make_str("");
  if (strcmp(nm, "getConnectivityManager") == 0 || strcmp(nm, "getActiveNetworkInfo") == 0)
    return bh3_make_obj("android/net/NetworkInfo");
  if (strcmp(nm, "getDefaultDisplay") == 0) return &g_disp_obj;
  if (strcmp(nm, "getResources") == 0) return &g_res_obj;
  if (strcmp(nm, "getConfiguration") == 0) return &g_cfg_obj;
  if (strcmp(nm, "getMainLooper") == 0 || strcmp(nm, "myLooper") == 0 ||
      strcmp(nm, "getLooper") == 0) return &g_looper_obj;
  if (strcmp(nm, "getApplicationContext") == 0) return &g_ctx_obj;
  if (strcmp(nm, "getClassLoader") == 0) return &g_classloader_obj;
  if (strcmp(nm, "getSystemService") == 0) return &g_wm_obj;
  if (strcmp(nm, "getDisplayMetrics") == 0) return &g_dm_obj;
  if (strcmp(nm, "toString") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    if (bo && bo->magic == BH3_JOBJ_MAGIC && bo->str[0]) return bh3_make_str(bo->str);
    return bh3_make_str(kPkgName);
  }
  if (strcmp(nm, "getExternalStorageState") == 0) return bh3_make_str("mounted");
  if (strcmp(nm, "getExternalStorageDirectory") == 0) return &g_files_obj;
  if (strcmp(nm, "getNativeLibraryDir") == 0) return bh3_make_str(kNativeLibDir);
  if (strcmp(nm, "getDeviceId") == 0 || strcmp(nm, "getAndroidId") == 0)
    return bh3_make_str("nx-switch-device-001");
  if (strcmp(nm, "invokeReturn") == 0 && id && strstr(id->cls, "ComboForUnity")) {
    const char *f = (arg0 && ((Bh3JniObj *)arg0)->magic == BH3_JOBJ_MAGIC) ? ((Bh3JniObj *)arg0)->str : "";
    const char *a = (arg1 && ((Bh3JniObj *)arg1)->magic == BH3_JOBJ_MAGIC) ? ((Bh3JniObj *)arg1)->str : "";
    return bh3_combo_invoke_return(f, a);
  }
  if (strcmp(nm, "put") == 0) {
    Bh3JniObj *mo = (Bh3JniObj *)obj;
    Bh3JniObj *ko = (Bh3JniObj *)arg0;
    Bh3JniObj *vo = (Bh3JniObj *)arg1;
    if (mo && mo->magic == BH3_JOBJ_MAGIC && mo->hdrs && ko && ko->magic == BH3_JOBJ_MAGIC) {
      int idx = mo->hdrs->cnt;
      if (idx < 32) {
        snprintf(mo->hdrs->keys[idx], sizeof(mo->hdrs->keys[idx]), "%s", ko->str);
        snprintf(mo->hdrs->vals[idx], sizeof(mo->hdrs->vals[idx]), "%s",
                 (vo && vo->magic == BH3_JOBJ_MAGIC) ? vo->str : "");
        mo->hdrs->cnt++;
      }
    }
    return NULL;
  }
  if (id && strstr(id->sig, ")Ljava/lang/String;")) return bh3_make_str("");
  if (id && strstr(id->sig, ")[B")) return jni_NewByteArray(NULL, 0);
  if (id && strstr(id->sig, ")[Ljava/lang/String;")) return &g_supported_abis_arr;
  return NULL;
}

/* ---- ComboForUnity offline auto-login + main-thread UnitySendMessage queue ---- */
typedef struct {
  char go[64];
  char meth[64];
  char msg[1024];
} Bh3PendingMsg;

static pthread_mutex_t g_smsg_mtx = PTHREAD_MUTEX_INITIALIZER;
static Bh3PendingMsg   g_smsg_q[16];
static int             g_smsg_head = 0;
static int             g_smsg_tail = 0;
static int             g_smsg_cnt  = 0;

static void bh3_queue_unity_msg(const char *go, const char *meth, const char *msg) {
  pthread_mutex_lock(&g_smsg_mtx);
  if (g_smsg_cnt < 16) {
    Bh3PendingMsg *m = &g_smsg_q[g_smsg_tail];
    snprintf(m->go, sizeof(m->go), "%s", go ? go : "");
    snprintf(m->meth, sizeof(m->meth), "%s", meth ? meth : "");
    snprintf(m->msg, sizeof(m->msg), "%s", msg ? msg : "");
    g_smsg_tail = (g_smsg_tail + 1) & 15;
    g_smsg_cnt++;
  }
  pthread_mutex_unlock(&g_smsg_mtx);
}

static void bh3_drain_unity_msgs(void) {
  if (!g_up.sendMessage) return;
  for (int i = 0; i < 8; i++) {
    Bh3PendingMsg item;
    pthread_mutex_lock(&g_smsg_mtx);
    if (g_smsg_cnt == 0) {
      pthread_mutex_unlock(&g_smsg_mtx);
      break;
    }
    item = g_smsg_q[g_smsg_head];
    g_smsg_head = (g_smsg_head + 1) & 15;
    g_smsg_cnt--;
    pthread_mutex_unlock(&g_smsg_mtx);
    hf_log_printf("[sdk] UnitySendMessage('%s', '%s', '%s')\n", item.go, item.meth, item.msg);
    g_up.sendMessage(&g_bh3_env_ptr, &g_unity_cls,
                     bh3_make_str(item.go), bh3_make_str(item.meth), bh3_make_str(item.msg));
  }
}

static void bh3_combo_invoke(const char *func, const char *param, int32_t idx) {
  const char *f = func ? func : "";
  const char *p = param ? param : "";
  hf_log_printf("[sdk] invoke(func='%s', param='%s', idx=%d)\n", f, p, (int)idx);
  char json[1024];
  if (strcmp(f, "login_init") == 0) {
    bh3_queue_unity_msg("MiHoYoSDK", "OnInitResponse",
                        "{\"ret\":0,\"msg\":\"\",\"data\":{}}");
    if (idx > 0) {
      snprintf(json, sizeof(json),
               "{\"index\":%d,\"data\":\"{\\\"ret\\\":0,\\\"msg\\\":\\\"\\\",\\\"data\\\":{}}\"}",
               (int)idx);
      bh3_queue_unity_msg("MiHoYoSDK", "OnGetInvokeResponse", json);
    }
  } else if (strcmp(f, "login_login") == 0) {
    if (idx > 0) {
      snprintf(json, sizeof(json),
               "{\"index\":%d,\"data\":\"{\\\"ret\\\":0,\\\"msg\\\":\\\"\\\",\\\"data\\\":{"
               "\\\"app_id\\\":1,\\\"channel_id\\\":1,\\\"account_type\\\":1,"
               "\\\"open_id\\\":\\\"700001\\\",\\\"combo_token\\\":\\\"offline-token-70\\\","
               "\\\"device_id\\\":\\\"nx-switch-device-001\\\",\\\"guest\\\":false,"
               "\\\"is_new_register\\\":false}}\"}",
               (int)idx);
      bh3_queue_unity_msg("MiHoYoSDK", "OnGetInvokeResponse", json);
    }
  } else if (idx > 0) {
    snprintf(json, sizeof(json),
             "{\"index\":%d,\"data\":\"{\\\"ret\\\":0,\\\"msg\\\":\\\"\\\",\\\"data\\\":{}}\"}",
             (int)idx);
    bh3_queue_unity_msg("MiHoYoSDK", "OnGetInvokeResponse", json);
  }
}

static void *bh3_combo_invoke_return(const char *func, const char *param) {
  const char *f = func ? func : "";
  const char *p = param ? param : "";
  const char *ret = "{}";
  if (strcmp(f, "info_get_cps") == 0) ret = "{}";
  else if (strstr(f, "open_id") || strstr(f, "uid")) ret = "700001";
  else if (strstr(f, "token")) ret = "offline-token-70";
  else if (strstr(f, "is_login")) ret = "true";
  else if (strstr(f, "account_name") || strstr(f, "asterisk_name")) ret = "BanhMi";
  else if (strstr(f, "bind_state")) ret = "{\"ret\":0,\"data\":{}}";
  else if (strncmp(f, "has_", 4) == 0) ret = "false";
  else if (strstr(f, "device")) ret = "nx-switch-device-001";
  hf_log_printf("[sdk] invokeReturn(func='%s', arg='%s') -> '%s'\n", f, p, ret);
  return bh3_make_str(ret);
}

static int needs_obj_args(const Bh3JniId *id) {
  if (!id) return 0;
  return (strcmp(id->name, "getString") == 0 || strcmp(id->name, "putString") == 0 ||
          strcmp(id->name, "getProperty") == 0 ||
          strcmp(id->name, "putInt") == 0 || strcmp(id->name, "remove") == 0 ||
          strcmp(id->name, "put") == 0 ||
          strcmp(id->name, "invokeReturn") == 0 ||
          strcmp(id->name, "open") == 0 || strcmp(id->name, "list") == 0 ||
          strcmp(id->name, "setTitle") == 0 || strcmp(id->name, "setMessage") == 0 ||
          strcmp(id->name, "encode") == 0 || strcmp(id->name, "decode") == 0 ||
          strcmp(id->name, "obtain") == 0 ||
          strcmp(id->name, "forName") == 0 ||
          strstr(id->cls, "ReflectionHelper") != NULL);
}
static void *jni_CallObjectMethod(void *env, void *obj, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL, *a2 = NULL;
  int64_t a0_j = 0;
  int32_t a0_i = 0;
  if (id && strcmp(id->name, "obtainMessage") == 0 && strstr(id->sig, "(I)")) {
    va_list ap; va_start(ap, mid);
    a0_i = va_arg(ap, int32_t);
    va_end(ap);
  } else if (id && strcmp(id->name, "putInt") == 0) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    a0_i = va_arg(ap, int32_t);
    va_end(ap);
  } else if (needs_obj_args(id)) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    if (strcmp(id->name, "getString") == 0 || strcmp(id->name, "putString") == 0 ||
        strcmp(id->name, "put") == 0 || strcmp(id->name, "invokeReturn") == 0 ||
        strstr(id->cls, "ReflectionHelper"))
      a1 = va_arg(ap, void *);
    if (strstr(id->cls, "ReflectionHelper"))
      a2 = va_arg(ap, void *);
    va_end(ap);
  }
  return dispatch_obj_call(obj, id, 0, a0, a1, a2, a0_j, a0_i);
}
static void *jni_CallObjectMethodV(void *env, void *obj, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL, *a2 = NULL;
  int64_t a0_j = 0;
  int32_t a0_i = 0;
  if (id && strcmp(id->name, "obtainMessage") == 0 && strstr(id->sig, "(I)")) {
    va_list cp; va_copy(cp, ap);
    a0_i = va_arg(cp, int32_t);
    va_end(cp);
  } else if (id && strcmp(id->name, "putInt") == 0) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    a0_i = va_arg(cp, int32_t);
    va_end(cp);
  } else if (needs_obj_args(id)) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    if (strcmp(id->name, "getString") == 0 || strcmp(id->name, "putString") == 0 ||
        strcmp(id->name, "put") == 0 || strcmp(id->name, "invokeReturn") == 0 ||
        strstr(id->cls, "ReflectionHelper"))
      a1 = va_arg(cp, void *);
    if (strstr(id->cls, "ReflectionHelper"))
      a2 = va_arg(cp, void *);
    va_end(cp);
  }
  return dispatch_obj_call(obj, id, 0, a0, a1, a2, a0_j, a0_i);
}
static void *jni_CallObjectMethodA(void *env, void *obj, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL, *a2 = NULL;
  int64_t a0_j = 0;
  int32_t a0_i = 0;
  if (args && id && strcmp(id->name, "obtainMessage") == 0 && strstr(id->sig, "(I)")) {
    a0_i = args[0].i;
  } else if (args && id && strcmp(id->name, "putInt") == 0) {
    a0 = args[0].l;
    a0_i = args[1].i;
  } else if (args && needs_obj_args(id)) {
    a0 = args[0].l;
    if (strcmp(id->name, "getString") == 0 || strcmp(id->name, "putString") == 0 ||
        strcmp(id->name, "put") == 0 || strcmp(id->name, "invokeReturn") == 0 ||
        strstr(id->cls, "ReflectionHelper"))
      a1 = args[1].l;
    if (strstr(id->cls, "ReflectionHelper"))
      a2 = args[2].l;
  }
  return dispatch_obj_call(obj, id, 0, a0, a1, a2, a0_j, a0_i);
}
static void *jni_CallStaticObjectMethod(void *env, void *cls, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL, *a2 = NULL;
  int64_t a0_j = 0;
  int32_t a0_i = 0;
  if (id && strcmp(id->name, "newInterfaceProxy") == 0) {
    va_list ap; va_start(ap, mid);
    a0_j = va_arg(ap, int64_t);
    va_end(ap);
  } else if (id && strstr(id->cls, "Array") && strcmp(id->name, "get") == 0) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    a0_i = va_arg(ap, int32_t);
    va_end(ap);
  } else if (needs_obj_args(id)) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    if (strstr(id->cls, "ReflectionHelper")) { a1 = va_arg(ap, void *); a2 = va_arg(ap, void *); }
    va_end(ap);
  }
  return dispatch_obj_call(cls, id, 1, a0, a1, a2, a0_j, a0_i);
}
static void *jni_CallStaticObjectMethodV(void *env, void *cls, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL, *a2 = NULL;
  int64_t a0_j = 0;
  int32_t a0_i = 0;
  if (id && strcmp(id->name, "newInterfaceProxy") == 0) {
    va_list cp; va_copy(cp, ap);
    a0_j = va_arg(cp, int64_t);
    va_end(cp);
  } else if (id && strstr(id->cls, "Array") && strcmp(id->name, "get") == 0) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    a0_i = va_arg(cp, int32_t);
    va_end(cp);
  } else if (needs_obj_args(id)) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    if (strstr(id->cls, "ReflectionHelper")) { a1 = va_arg(cp, void *); a2 = va_arg(cp, void *); }
    va_end(cp);
  }
  return dispatch_obj_call(cls, id, 1, a0, a1, a2, a0_j, a0_i);
}
static void *jni_CallStaticObjectMethodA(void *env, void *cls, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL, *a2 = NULL;
  int64_t a0_j = 0;
  int32_t a0_i = 0;
  if (args && id && strcmp(id->name, "newInterfaceProxy") == 0) {
    a0_j = args[0].j;
  } else if (args && id && strstr(id->cls, "Array") && strcmp(id->name, "get") == 0) {
    a0 = args[0].l;
    a0_i = args[1].i;
  } else if (args && needs_obj_args(id)) {
    a0 = args[0].l;
    if (strstr(id->cls, "ReflectionHelper")) { a1 = args[1].l; a2 = args[2].l; }
  }
  return dispatch_obj_call(cls, id, 1, a0, a1, a2, a0_j, a0_i);
}

static void *dispatch_obj_field(void *obj, Bh3JniId *id) {
  (void)obj;
  const char *nm = id ? id->name : "?";
  static int s_flog = 0;
  if (g_hf_cfg.log_jni && s_flog++ < 400) hf_log_printf("[jni] GetObjField('%s.%s' %s)\n", id ? id->cls : "?", nm, id ? id->sig : "?");
  if (strcmp(nm, "currentActivity") == 0) return &g_ctx_obj;
  if (strcmp(nm, "sourceDir") == 0 || strcmp(nm, "publicSourceDir") == 0) return bh3_make_str(kManagedApk);
  if (strcmp(nm, "nativeLibraryDir") == 0) return bh3_make_str(kNativeLibDir);
  if (strcmp(nm, "dataDir") == 0) return bh3_make_str(kManagedFiles);
  if (strcmp(nm, "versionName") == 0) return bh3_make_str("7.0.0");
  if (strcmp(nm, "packageName") == 0) return bh3_make_str(kPkgName);
  if (strcmp(nm, "applicationInfo") == 0) return &g_appinfo_obj;
  if (strcmp(nm, "MODEL") == 0) return bh3_make_str("Nintendo Switch");
  if (strcmp(nm, "MANUFACTURER") == 0 || strcmp(nm, "BRAND") == 0) return bh3_make_str("Nintendo");
  if (strcmp(nm, "HARDWARE") == 0 || strcmp(nm, "BOARD") == 0) return bh3_make_str("tegra210");
  if (strcmp(nm, "DEVICE") == 0) return bh3_make_str("nx");
  if (strcmp(nm, "PRODUCT") == 0) return bh3_make_str("Switch");
  if (strcmp(nm, "FINGERPRINT") == 0) return bh3_make_str("Nintendo/Switch/nx:11/R/1:user/release-keys");
  if (strcmp(nm, "CPU_ABI") == 0) return bh3_make_str("arm64-v8a");
  if (strcmp(nm, "CPU_ABI2") == 0) return bh3_make_str("");
  if (strcmp(nm, "SUPPORTED_ABIS") == 0) return &g_supported_abis_arr;
  if (strcmp(nm, "RELEASE") == 0) return bh3_make_str("11");
  if (strcmp(nm, "PROPERTY_OUTPUT_SAMPLE_RATE") == 0)
    return bh3_make_str("android.media.property.OUTPUT_SAMPLE_RATE");
  if (strcmp(nm, "PROPERTY_OUTPUT_FRAMES_PER_BUFFER") == 0)
    return bh3_make_str("android.media.property.OUTPUT_FRAMES_PER_BUFFER");
  if (id && strstr(id->sig, "Ljava/lang/String;")) return bh3_make_str("");
  return NULL;
}

static void *jni_GetObjectField(void *env, void *obj, void *fid) {
  (void)env; return dispatch_obj_field(obj, (Bh3JniId *)fid);
}
static uint8_t jni_GetBoolField(void *env, void *obj, void *fid) {
  (void)env; (void)obj; (void)fid; return 0;
}
static int32_t jni_GetIntField(void *env, void *obj, void *fid) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)fid;
  const char *nm = id ? id->name : "?";
  if (strcmp(nm, "what") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    return (bo && bo->magic == BH3_JOBJ_MAGIC) ? bo->int_val : 0;
  }
  if (strcmp(nm, "widthPixels") == 0) return 1280;
  if (strcmp(nm, "heightPixels") == 0) return 720;
  if (strcmp(nm, "densityDpi") == 0) return 320;
  if (strcmp(nm, "orientation") == 0) return 2;
  if (strcmp(nm, "SDK_INT") == 0) return 30;
  if (strcmp(nm, "versionCode") == 0) return 1;
  return 0;
}
static int64_t jni_GetLongField(void *env, void *obj, void *fid) {
  (void)env; (void)obj; (void)fid; return 0;
}
static float jni_GetFloatField(void *env, void *obj, void *fid) {
  (void)env; (void)obj;
  Bh3JniId *id = (Bh3JniId *)fid;
  const char *nm = id ? id->name : "?";
  if (strcmp(nm, "density") == 0 || strcmp(nm, "scaledDensity") == 0) return 2.0f;
  if (strcmp(nm, "xdpi") == 0 || strcmp(nm, "ydpi") == 0) return 320.0f;
  return 0.0f;
}

static int32_t dispatch_int_call(void *obj, Bh3JniId *id, int32_t arg0_i) {
  const char *nm = id ? id->name : "?";
  Bh3JniObj *bo = (Bh3JniObj *)obj;
  if (bo && bo->magic == BH3_JOBJ_MAGIC &&
      strcmp(bo->kind, "android/view/MotionEvent") == 0 && bo->buf_ptr) {
    Bh3MotionEvent *ev = (Bh3MotionEvent *)bo->buf_ptr;
    if (strcmp(nm, "getAction") == 0) return ev->action;
    if (strcmp(nm, "getActionMasked") == 0) return ev->action & 0xFF;
    if (strcmp(nm, "getActionIndex") == 0) return (ev->action >> 8) & 0xFF;
    if (strcmp(nm, "getSource") == 0) return ev->source;
    if (strcmp(nm, "getDeviceId") == 0) return ev->device_id;
    if (strcmp(nm, "getPointerCount") == 0) return ev->pointer_count;
    if (strcmp(nm, "getPointerId") == 0) {
      int idx = (arg0_i >= 0 && arg0_i < ev->pointer_count) ? arg0_i : 0;
      return ev->pointer_id[idx];
    }
    if (strcmp(nm, "getToolType") == 0) return 1; /* TOOL_TYPE_FINGER */
    if (strcmp(nm, "getHistorySize") == 0 || strcmp(nm, "getMetaState") == 0 ||
        strcmp(nm, "getButtonState") == 0 || strcmp(nm, "getFlags") == 0 ||
        strcmp(nm, "getEdgeFlags") == 0) return 0;
  }
  if (strcmp(nm, "length") == 0) {
    if (bo && bo->magic == BH3_JOBJ_MAGIC) {
      if (bo->arr_data) return bo->arr_len;
      return (int32_t)strlen(bo->str);
    }
    return 0;
  }
  if (strcmp(nm, "hashCode") == 0) {
    if (bo && bo->magic == BH3_JOBJ_MAGIC && bo->str[0]) {
      uint32_t h = 0;
      for (const unsigned char *p = (const unsigned char *)bo->str; *p; p++)
        h = h * 31u + *p;
      return h ? (int32_t)h : 1;
    }
    return 1;
  }
  if (strcmp(nm, "available") == 0) {
    if (bo && bo->magic == BH3_JOBJ_MAGIC && bo->stream_fp) {
      int64_t rem = bo->stream_size - bo->stream_pos;
      return (rem > 0) ? (int32_t)rem : 0;
    }
    return 0;
  }
  if (strcmp(nm, "indexOf") == 0) return -1;
  if (strcmp(nm, "getNativeOutputSampleRate") == 0) return 48000;
  if (strcmp(nm, "getWidth") == 0) return 1280;
  if (strcmp(nm, "getHeight") == 0) return 720;
  if (strcmp(nm, "getRotation") == 0) return 0;
  if (strcmp(nm, "getOrientation") == 0) return 0;
  if (id && (strstr(id->cls, "miHoYo") || strstr(id->cls, "MoleMole") || strstr(id->cls, "UnityPlayer"))) {
    static int s_bhi = 0;
    if (g_hf_cfg.log_jni && s_bhi++ < 120) hf_log_printf("[jni] CallInt('%s.%s' %s)\n", id->cls, nm, id->sig);
  }
  if (strcmp(nm, "getType") == 0) return 1; /* ConnectivityManager.TYPE_WIFI */
  if (strcmp(nm, "getApiLevel") == 0) return 30;
  return 0;
}
static int32_t jni_stream_read(Bh3JniObj *bo, Bh3JniId *id, Bh3JniObj *arr, int32_t off, int32_t len) {
  int32_t ret = -1;
  if (bo && bo->magic == BH3_JOBJ_MAGIC && bo->stream_fp) {
    if (strcmp(id->sig, "()I") == 0) {
      uint8_t b = 0;
      if (fread(&b, 1, 1, bo->stream_fp) == 1) {
        bo->stream_pos++;
        ret = (int32_t)b;
      }
    } else if (arr && arr->magic == BH3_JOBJ_MAGIC && arr->arr_data) {
      int32_t r_off = 0, r_len = arr->arr_len;
      if (strstr(id->sig, "([BII)")) {
        r_off = off;
        r_len = len;
      }
      if (r_off >= 0 && r_len > 0 && r_off + r_len <= arr->arr_len) {
        size_t got = fread((uint8_t *)arr->arr_data + r_off, 1, (size_t)r_len, bo->stream_fp);
        if (got > 0) {
          bo->stream_pos += (int64_t)got;
          ret = (int32_t)got;
        }
      } else if (r_len == 0) {
        ret = 0;
      }
    }
  }
  static int s_rlog = 0;
  if (s_rlog++ < 20) {
    hf_log_printf("[jni/io] InputStream.read('%s' pos=%lld/%lld) -> %d\n",
                  id->sig, (long long)(bo ? bo->stream_pos : 0),
                  (long long)(bo ? bo->stream_size : 0), (int)ret);
  }
  return ret;
}
static int32_t jni_CallIntMethod(void *env, void *obj, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  if (id && strcmp(id->name, "getInt") == 0) {
    va_list ap; va_start(ap, mid);
    Bh3JniObj *ko = (Bh3JniObj *)va_arg(ap, void *);
    int32_t def = va_arg(ap, int32_t);
    va_end(ap);
    return pref_get_int((ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "", def);
  }
  if (id && strcmp(id->name, "read") == 0) {
    Bh3JniObj *arr = NULL; int32_t off = 0, len = 0;
    if (strstr(id->sig, "([B")) {
      va_list ap; va_start(ap, mid);
      arr = (Bh3JniObj *)va_arg(ap, void *);
      if (strstr(id->sig, "([BII)")) { off = va_arg(ap, int32_t); len = va_arg(ap, int32_t); }
      va_end(ap);
    }
    return jni_stream_read((Bh3JniObj *)obj, id, arr, off, len);
  }
  int32_t a0_i = 0;
  if (id && id->sig[0] == '(' && id->sig[1] == 'I') {
    va_list ap; va_start(ap, mid);
    a0_i = va_arg(ap, int32_t);
    va_end(ap);
  }
  return dispatch_int_call(obj, id, a0_i);
}
static int32_t jni_CallIntMethodV(void *env, void *obj, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  if (id && strcmp(id->name, "getInt") == 0) {
    va_list cp; va_copy(cp, ap);
    Bh3JniObj *ko = (Bh3JniObj *)va_arg(cp, void *);
    int32_t def = va_arg(cp, int32_t);
    va_end(cp);
    return pref_get_int((ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "", def);
  }
  if (id && strcmp(id->name, "read") == 0) {
    Bh3JniObj *arr = NULL; int32_t off = 0, len = 0;
    if (strstr(id->sig, "([B")) {
      va_list cp; va_copy(cp, ap);
      arr = (Bh3JniObj *)va_arg(cp, void *);
      if (strstr(id->sig, "([BII)")) { off = va_arg(cp, int32_t); len = va_arg(cp, int32_t); }
      va_end(cp);
    }
    return jni_stream_read((Bh3JniObj *)obj, id, arr, off, len);
  }
  int32_t a0_i = 0;
  if (id && id->sig[0] == '(' && id->sig[1] == 'I') {
    va_list cp; va_copy(cp, ap);
    a0_i = va_arg(cp, int32_t);
    va_end(cp);
  }
  return dispatch_int_call(obj, id, a0_i);
}
static int32_t jni_CallIntMethodA(void *env, void *obj, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  if (args && id && strcmp(id->name, "getInt") == 0) {
    Bh3JniObj *ko = (Bh3JniObj *)args[0].l;
    return pref_get_int((ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "", args[1].i);
  }
  if (id && strcmp(id->name, "read") == 0) {
    Bh3JniObj *arr = (args && strstr(id->sig, "([B")) ? (Bh3JniObj *)args[0].l : NULL;
    int32_t off = (args && strstr(id->sig, "([BII)")) ? args[1].i : 0;
    int32_t len = (args && strstr(id->sig, "([BII)")) ? args[2].i : 0;
    return jni_stream_read((Bh3JniObj *)obj, id, arr, off, len);
  }
  int32_t a0_i = (args && id && id->sig[0] == '(' && id->sig[1] == 'I') ? args[0].i : 0;
  return dispatch_int_call(obj, id, a0_i);
}
static int32_t dispatch_static_int_call(Bh3JniId *id, void *arg0) {
  if (id && strcmp(id->name, "getLength") == 0 && arg0) {
    Bh3JniObj *ao = (Bh3JniObj *)arg0;
    if (ao->magic == BH3_JOBJ_MAGIC) return ao->arr_len;
  }
  return dispatch_int_call(NULL, id, 0);
}
static int32_t jni_CallStaticIntMethod(void *env, void *cls, void *mid, ...) {
  (void)env; (void)cls;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL;
  if (id && strcmp(id->name, "getLength") == 0) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    va_end(ap);
  }
  return dispatch_static_int_call(id, a0);
}
static int32_t jni_CallStaticIntMethodV(void *env, void *cls, void *mid, va_list ap) {
  (void)env; (void)cls;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL;
  if (id && strcmp(id->name, "getLength") == 0) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    va_end(cp);
  }
  return dispatch_static_int_call(id, a0);
}
static int32_t jni_CallStaticIntMethodA(void *env, void *cls, void *mid, const Bh3JValue *args) {
  (void)env; (void)cls;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = (args && id && strcmp(id->name, "getLength") == 0) ? args[0].l : NULL;
  return dispatch_static_int_call(id, a0);
}
static int64_t dispatch_long_call(void *obj, Bh3JniId *id, int64_t arg0_j) {
  const char *nm = id ? id->name : "?";
  Bh3JniObj *bo = (Bh3JniObj *)obj;
  if (bo && bo->magic == BH3_JOBJ_MAGIC &&
      strcmp(bo->kind, "android/view/MotionEvent") == 0 && bo->buf_ptr) {
    Bh3MotionEvent *ev = (Bh3MotionEvent *)bo->buf_ptr;
    if (strcmp(nm, "getEventTime") == 0 || strcmp(nm, "getHistoricalEventTime") == 0)
      return ev->event_time_ms;
    if (strcmp(nm, "getDownTime") == 0)
      return ev->down_time_ms;
  }
  if (strcmp(nm, "longValue") == 0) {
    return (bo && bo->magic == BH3_JOBJ_MAGIC) ? bo->native_ptr : 0;
  }
  if (strcmp(nm, "skip") == 0 && bo && bo->magic == BH3_JOBJ_MAGIC && bo->stream_fp) {
    if (arg0_j > 0 && fseek(bo->stream_fp, (long)arg0_j, SEEK_CUR) == 0) {
      bo->stream_pos += arg0_j;
      if (bo->stream_pos > bo->stream_size) bo->stream_pos = bo->stream_size;
      return arg0_j;
    }
    return 0;
  }
  return 0;
}
static int64_t jni_CallLongMethod(void *env, void *obj, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  int64_t a0 = 0;
  if (id && strcmp(id->name, "skip") == 0) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, int64_t);
    va_end(ap);
  }
  return dispatch_long_call(obj, id, a0);
}
static int64_t jni_CallLongMethodV(void *env, void *obj, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  int64_t a0 = 0;
  if (id && strcmp(id->name, "skip") == 0) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, int64_t);
    va_end(cp);
  }
  return dispatch_long_call(obj, id, a0);
}
static int64_t jni_CallLongMethodA(void *env, void *obj, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  int64_t a0 = (args && id && strcmp(id->name, "skip") == 0) ? args[0].j : 0;
  return dispatch_long_call(obj, id, a0);
}
static float dispatch_float_call(void *obj, Bh3JniId *id, int32_t a0_i, int32_t a1_i) {
  const char *nm = id ? id->name : "?";
  if (strcmp(nm, "getRefreshRate") == 0) return 60.0f;
  Bh3JniObj *bo = (Bh3JniObj *)obj;
  if (bo && bo->magic == BH3_JOBJ_MAGIC &&
      strcmp(bo->kind, "android/view/MotionEvent") == 0 && bo->buf_ptr) {
    Bh3MotionEvent *ev = (Bh3MotionEvent *)bo->buf_ptr;
    int idx = (a0_i >= 0 && a0_i < ev->pointer_count) ? a0_i : 0;
    if (strcmp(nm, "getX") == 0 || strcmp(nm, "getRawX") == 0 ||
        strcmp(nm, "getHistoricalX") == 0) {
      static int s_gx = 0;
      if (s_gx++ < 10) hf_log_printf("[input/ev] MotionEvent.%s(%d) -> %.1f\n", nm, idx, ev->x[idx]);
      return ev->x[idx];
    }
    if (strcmp(nm, "getY") == 0 || strcmp(nm, "getRawY") == 0 ||
        strcmp(nm, "getHistoricalY") == 0) {
      static int s_gy = 0;
      if (s_gy++ < 10) hf_log_printf("[input/ev] MotionEvent.%s(%d) -> %.1f\n", nm, idx, ev->y[idx]);
      return ev->y[idx];
    }
    if (strcmp(nm, "getPressure") == 0 || strcmp(nm, "getHistoricalPressure") == 0) return 1.0f;
    if (strcmp(nm, "getSize") == 0 || strcmp(nm, "getHistoricalSize") == 0) return 0.1f;
    if (strcmp(nm, "getTouchMajor") == 0 || strcmp(nm, "getTouchMinor") == 0) return 10.0f;
    if (strcmp(nm, "getXPrecision") == 0 || strcmp(nm, "getYPrecision") == 0) return 1.0f;
    if (strcmp(nm, "getAxisValue") == 0) {
      int idx2 = (strncmp(id->sig, "(II)", 4) == 0 &&
                  a1_i >= 0 && a1_i < ev->pointer_count) ? a1_i : 0;
      if (a0_i == 0) return ev->x[idx2];
      if (a0_i == 1) return ev->y[idx2];
      return 0.0f;
    }
  }
  return 0.0f;
}
static float jni_CallFloatMethod(void *env, void *obj, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  int32_t a0 = 0, a1 = 0;
  if (id && id->sig[0] == '(' && id->sig[1] == 'I') {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, int32_t);
    if (id->sig[2] == 'I') a1 = va_arg(ap, int32_t);
    va_end(ap);
  }
  return dispatch_float_call(obj, id, a0, a1);
}
static float jni_CallFloatMethodV(void *env, void *obj, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  int32_t a0 = 0, a1 = 0;
  if (id && id->sig[0] == '(' && id->sig[1] == 'I') {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, int32_t);
    if (id->sig[2] == 'I') a1 = va_arg(cp, int32_t);
    va_end(cp);
  }
  return dispatch_float_call(obj, id, a0, a1);
}
static float jni_CallFloatMethodA(void *env, void *obj, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  int32_t a0 = 0, a1 = 0;
  if (args && id && id->sig[0] == '(' && id->sig[1] == 'I') {
    a0 = args[0].i;
    if (id->sig[2] == 'I') a1 = args[1].i;
  }
  return dispatch_float_call(obj, id, a0, a1);
}
static uint8_t dispatch_bool_call(void *obj, Bh3JniId *id, void *arg0) {
  const char *nm = id ? id->name : "?";
  if (id && (strstr(id->cls, "miHoYo") || strstr(id->cls, "MoleMole") || strstr(id->cls, "UnityPlayer"))) {
    static int s_bhb = 0;
    if (g_hf_cfg.log_jni && s_bhb++ < 120) hf_log_printf("[jni] CallBool('%s.%s' %s)\n", id->cls, nm, id->sig);
  }
  if (strcmp(nm, "contains") == 0) {
    Bh3JniObj *ko = (Bh3JniObj *)arg0;
    return pref_contains((ko && ko->magic == BH3_JOBJ_MAGIC) ? ko->str : "");
  }
  if (strcmp(nm, "commit") == 0) {
    pref_save_disk();
    return 1;
  }
  if (strcmp(nm, "isArray") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    return (bo && bo->magic == BH3_JOBJ_MAGIC && bo->kind[0] == '[') ? 1 : 0;
  }
  if (strcmp(nm, "isConnected") == 0 ||
      strcmp(nm, "isConnectedOrConnecting") == 0 ||
      strcmp(nm, "isAvailable") == 0) return 1;
  if (strcmp(nm, "exists") == 0) return 1;
  if (strcmp(nm, "loadLibrary") == 0) {
    if (g_hf_cfg.log_jni) hf_log_printf("[jni] loadLibrary() -> true\n");
    return 1;
  }
  if (strcmp(nm, "isEmpty") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    if (bo && bo->magic == BH3_JOBJ_MAGIC) return bo->str[0] == '\0' ? 1 : 0;
    return 1;
  }
  return 0;
}
static uint8_t jni_CallBoolMethod(void *env, void *obj, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL;
  if (id && strcmp(id->name, "contains") == 0) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    va_end(ap);
  }
  return dispatch_bool_call(obj, id, a0);
}
static uint8_t jni_CallBoolMethodV(void *env, void *obj, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL;
  if (id && strcmp(id->name, "contains") == 0) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    va_end(cp);
  }
  return dispatch_bool_call(obj, id, a0);
}
static uint8_t jni_CallBoolMethodA(void *env, void *obj, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = (args && id && strcmp(id->name, "contains") == 0) ? args[0].l : NULL;
  return dispatch_bool_call(obj, id, a0);
}
/* ---- UnityWebRequest HTTP/1.1 client over in-process bh3_vloop ---- */
static int bh3_contains_ci(const char *hay, const char *needle) {
  if (!hay || !needle || !needle[0]) return 0;
  size_t nlen = strlen(needle);
  for (const char *p = hay; *p; p++) {
    if (strncasecmp(p, needle, nlen) == 0) return 1;
  }
  return 0;
}

static void bh3_webreq_fail(int64_t ptr, int32_t code, const char *msg) {
  if (!g_wr.errorCallback) return;
  Bh3JniObj *ms = bh3_make_str(msg ? msg : "Request failed");
  g_wr.errorCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, code, ms);
}

static int bh3_parse_http_url(const char *url, char *host, size_t host_cap,
                              uint16_t *out_port, char *path, size_t path_cap) {
  if (!url || !url[0]) return -1;
  int is_https = 0;
  const char *p = url;
  if (strncmp(p, "http://", 7) == 0) p += 7;
  else if (strncmp(p, "https://", 8) == 0) { p += 8; is_https = 1; }
  else return -1;
  const char *slash = strchr(p, '/');
  const char *host_end = slash ? slash : (p + strlen(p));
  const char *colon = NULL;
  for (const char *q = p; q < host_end; q++) {
    if (*q == ':') { colon = q; break; }
  }
  size_t hlen = (size_t)((colon ? colon : host_end) - p);
  if (hlen == 0 || hlen >= host_cap) return -1;
  memcpy(host, p, hlen);
  host[hlen] = '\0';
  uint16_t port = is_https ? 443 : 80;
  if (colon) {
    int pv = atoi(colon + 1);
    if (pv > 0 && pv <= 65535) port = (uint16_t)pv;
  }
  *out_port = port;
  if (slash && slash[0]) snprintf(path, path_cap, "%s", slash);
  else snprintf(path, path_cap, "/");
  return 0;
}

static int bh3_vloop_send_all(int fd, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  size_t off = 0;
  while (off < len) {
    ssize_t n = bh3_vloop_send(fd, p + off, len - off, 0);
    if (n <= 0) return -1;
    off += (size_t)n;
  }
  return 0;
}

static void bh3_webreq_run(Bh3JniObj *wr) {
  if (!wr || wr->magic != BH3_JOBJ_MAGIC) return;
  int64_t ptr = wr->native_ptr;
  if (!g_wr.captured) {
    hf_log_printf("[web/ERR] callbacks not captured yet!\n");
    return;
  }
  char host[128], path[512];
  uint16_t port = 80;
  if (bh3_parse_http_url(wr->url, host, sizeof(host), &port, path, sizeof(path)) != 0) {
    hf_log_printf("[web] malformed URL: '%s'\n", wr->url);
    bh3_webreq_fail(ptr, 3, "Malformed URL");
    return;
  }

  /* Short-circuit external analytics/crash telemetry and weather polling cleanly */
  if (strstr(host, "appsflyer-report") || strstr(host, "client-report") ||
      strstr(path, "/game_weather/")) {
    int is_weather = (strstr(path, "/game_weather/") != NULL);
    static int s_tel_cnt = 0;
    static int s_wx_cnt = 0;
    if (is_weather) {
      if (s_wx_cnt++ < 4) {
        hf_log_printf("[web] weather short-circuit 200 OK (%s%s)\n", host, path);
      }
    } else if (s_tel_cnt++ < 8) {
      hf_log_printf("[web] telemetry short-circuit 200 OK (%s)\n", host);
    }
    const uint8_t *resp = is_weather
        ? (const uint8_t *)"{\"retcode\":0,\"data\":{}}"
        : (const uint8_t *)"{}";
    int32_t rlen = is_weather ? 23 : 2;
    if (g_wr.responseCodeCallback) g_wr.responseCodeCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, 200);
    if (g_wr.contentLengthCallback) g_wr.contentLengthCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, rlen);
    if (g_wr.downloadCallback) {
      uint8_t ok_buf[32];
      memcpy(ok_buf, resp, (size_t)rlen);
      Bh3JniObj *ok_bb = (Bh3JniObj *)jni_NewDirectByteBuffer(NULL, ok_buf, rlen);
      g_wr.downloadCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, ok_bb, rlen);
    }
    return;
  }

  /* Gather upload body if any */
  size_t body_cap = 0, body_len = 0;
  uint8_t *body = NULL;
  uint8_t io_buf[16384];
  Bh3JniObj *io_bb = (Bh3JniObj *)jni_NewDirectByteBuffer(NULL, io_buf, (int64_t)sizeof(io_buf));
  if (g_wr.uploadCallback && (strcmp(wr->method, "POST") == 0 || strcmp(wr->method, "PUT") == 0)) {
    for (int iter = 0; iter < 64; iter++) {
      int32_t got = g_wr.uploadCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, io_bb);
      if (got <= 0) break;
      if (got > (int32_t)sizeof(io_buf)) got = (int32_t)sizeof(io_buf);
      if (body_len + (size_t)got > body_cap) {
        size_t ncap = body_cap ? body_cap * 2 : 16384;
        while (ncap < body_len + (size_t)got) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(body, ncap);
        if (!nb) break;
        body = nb;
        body_cap = ncap;
      }
      memcpy(body + body_len, io_buf, (size_t)got);
      body_len += (size_t)got;
    }
  }

  hf_log_printf("[web] %s %s (host=%s:%u path=%s body=%zu hdrs=%d)\n",
                wr->method, wr->url, host, (unsigned)port, path,
                body_len, wr->hdrs ? wr->hdrs->cnt : 0);

  /* Always route to in-process virtual loopback 127.0.0.1:<port> */
  int fd = bh3_vloop_socket(2 /* AF_INET */, 1 /* SOCK_STREAM */, 0);
  if (fd < 0) {
    free(body);
    bh3_webreq_fail(ptr, 6, "Cannot create socket");
    return;
  }
  struct { int64_t tv_sec; int64_t tv_usec; } tv = { 5, 0 };
  bh3_vloop_setsockopt(fd, 1, 20 /* SO_RCVTIMEO */, &tv, (unsigned)sizeof(tv));
  bh3_vloop_setsockopt(fd, 1, 21 /* SO_SNDTIMEO */, &tv, (unsigned)sizeof(tv));

  uint8_t sa[16];
  memset(sa, 0, sizeof(sa));
  sa[0] = 2; sa[1] = 0; /* AF_INET */
  sa[2] = (uint8_t)(port >> 8);
  sa[3] = (uint8_t)(port & 0xFF);
  sa[4] = 127; sa[5] = 0; sa[6] = 0; sa[7] = 1;
  if (bh3_vloop_connect(fd, sa, (unsigned)sizeof(sa)) != 0) {
    hf_log_printf("[web] connect 127.0.0.1:%u refused (url=%s)\n", (unsigned)port, wr->url);
    bh3_vloop_close(fd);
    free(body);
    bh3_webreq_fail(ptr, 5, "Cannot connect to destination host");
    return;
  }

  /* Format HTTP/1.1 request headers */
  char req_hdr[4096];
  int hpos = snprintf(req_hdr, sizeof(req_hdr),
                      "%s %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n",
                      wr->method, path, host, (unsigned)port);
  if (wr->hdrs) {
    for (int i = 0; i < wr->hdrs->cnt && hpos < (int)sizeof(req_hdr) - 128; i++) {
      const char *k = wr->hdrs->keys[i];
      if (strcasecmp(k, "Host") == 0 || strcasecmp(k, "Connection") == 0 ||
          strcasecmp(k, "Content-Length") == 0) continue;
      hpos += snprintf(req_hdr + hpos, sizeof(req_hdr) - (size_t)hpos,
                       "%s: %s\r\n", k, wr->hdrs->vals[i]);
    }
  }
  if (body_len > 0 && hpos < (int)sizeof(req_hdr) - 64) {
    hpos += snprintf(req_hdr + hpos, sizeof(req_hdr) - (size_t)hpos,
                     "Content-Length: %zu\r\n", body_len);
  }
  if (hpos < (int)sizeof(req_hdr) - 4) {
    hpos += snprintf(req_hdr + hpos, sizeof(req_hdr) - (size_t)hpos, "\r\n");
  }

  if (bh3_vloop_send_all(fd, req_hdr, (size_t)hpos) != 0 ||
      (body_len > 0 && bh3_vloop_send_all(fd, body, body_len) != 0)) {
    hf_log_printf("[web] send failed for %s\n", wr->url);
    bh3_vloop_close(fd);
    free(body);
    bh3_webreq_fail(ptr, 6, "Failed to send request");
    return;
  }
  free(body);
  body = NULL;

  /* Read HTTP response headers */
  size_t rbuf_cap = 32768;
  uint8_t *rbuf = (uint8_t *)malloc(rbuf_cap);
  if (!rbuf) {
    bh3_vloop_close(fd);
    bh3_webreq_fail(ptr, 1, "Out of memory");
    return;
  }
  size_t rlen = 0, hdr_end = 0;
  while (rlen < rbuf_cap - 1) {
    ssize_t n = bh3_vloop_recv(fd, rbuf + rlen, rbuf_cap - 1 - rlen, 0);
    if (n <= 0) break;
    rlen += (size_t)n;
    rbuf[rlen] = '\0';
    char *sep = strstr((char *)rbuf, "\r\n\r\n");
    if (sep) { hdr_end = (size_t)((sep - (char *)rbuf) + 4); break; }
  }
  if (hdr_end == 0) {
    hf_log_printf("[web] incomplete HTTP response from 127.0.0.1:%u (got %zu B)\n",
                  (unsigned)port, rlen);
    free(rbuf);
    bh3_vloop_close(fd);
    bh3_webreq_fail(ptr, 6, "Empty or invalid HTTP response");
    return;
  }

  int status_code = 200;
  int content_len = -1;
  int is_chunked = 0;
  char *line = (char *)rbuf;
  rbuf[hdr_end - 2] = '\0';
  char *crlf = strstr(line, "\r\n");
  if (crlf) *crlf = '\0';
  const char *sp = strchr(line, ' ');
  if (sp) status_code = atoi(sp + 1);
  if (g_wr.responseCodeCallback) {
    g_wr.responseCodeCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, status_code);
  }
  if (crlf) {
    char *cur = crlf + 2;
    while (cur < (char *)rbuf + hdr_end - 2 && *cur) {
      char *nxt = strstr(cur, "\r\n");
      if (nxt) *nxt = '\0';
      char *col = strchr(cur, ':');
      if (col) {
        *col = '\0';
        char *val = col + 1;
        while (*val == ' ' || *val == '\t') val++;
        if (strcasecmp(cur, "Content-Length") == 0) content_len = atoi(val);
        else if (strcasecmp(cur, "Transfer-Encoding") == 0 && bh3_contains_ci(val, "chunked")) is_chunked = 1;
        if (g_wr.headerCallback) {
          Bh3JniObj *ks = bh3_make_str(cur);
          Bh3JniObj *vs = bh3_make_str(val);
          g_wr.headerCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, ks, vs);
        }
      }
      if (!nxt) break;
      cur = nxt + 2;
    }
  }
  if (content_len >= 0 && g_wr.contentLengthCallback) {
    g_wr.contentLengthCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, content_len);
  }

  /* Gather leftover body bytes after header */
  size_t rem_len = rlen - hdr_end;
  size_t raw_cap = rem_len > 16384 ? rem_len : 16384;
  uint8_t *raw = (uint8_t *)malloc(raw_cap);
  size_t raw_len = 0;
  if (raw && rem_len > 0) {
    memcpy(raw, rbuf + hdr_end, rem_len);
    raw_len = rem_len;
  }
  free(rbuf);

  /* Read rest of body until EOF (or Content-Length reached) */
  if (raw && strcasecmp(wr->method, "HEAD") != 0) {
    while (content_len < 0 || (int)raw_len < content_len) {
      if (raw_len + 16384 > raw_cap) {
        size_t ncap = raw_cap * 2;
        if (ncap > 4u * 1024u * 1024u) break;
        uint8_t *nr = (uint8_t *)realloc(raw, ncap);
        if (!nr) break;
        raw = nr;
        raw_cap = ncap;
      }
      ssize_t n = bh3_vloop_recv(fd, raw + raw_len, raw_cap - raw_len, 0);
      if (n <= 0) break;
      raw_len += (size_t)n;
    }
  }
  bh3_vloop_close(fd);

  /* Decode chunked transfer encoding if needed */
  uint8_t *payload = raw;
  size_t payload_len = raw_len;
  uint8_t *decoded = NULL;
  if (is_chunked && raw && raw_len > 0) {
    decoded = (uint8_t *)malloc(raw_len + 1);
    if (decoded) {
      size_t src = 0, dst = 0;
      while (src < raw_len) {
        size_t sz = 0;
        while (src < raw_len && raw[src] != '\r' && raw[src] != '\n' && raw[src] != ';') {
          uint8_t c = raw[src++];
          size_t v = 0;
          if (c >= '0' && c <= '9') v = (size_t)(c - '0');
          else if (c >= 'a' && c <= 'f') v = (size_t)(c - 'a' + 10);
          else if (c >= 'A' && c <= 'F') v = (size_t)(c - 'A' + 10);
          else break;
          sz = (sz << 4) | v;
        }
        while (src < raw_len && raw[src] != '\n') src++;
        if (src < raw_len && raw[src] == '\n') src++;
        if (sz == 0) break;
        if (src + sz > raw_len) sz = raw_len - src;
        memcpy(decoded + dst, raw + src, sz);
        dst += sz;
        src += sz;
        if (src + 1 < raw_len && raw[src] == '\r' && raw[src + 1] == '\n') src += 2;
        else if (src < raw_len && raw[src] == '\n') src++;
      }
      payload = decoded;
      payload_len = dst;
    }
  }

  hf_log_printf("[web] <- HTTP %d (%zu bytes, chunked=%d) for %s\n",
                status_code, payload_len, is_chunked, path);

  /* Deliver body via downloadCallback */
  if (g_wr.downloadCallback && payload) {
    size_t off = 0;
    while (off < payload_len) {
      size_t chunk = payload_len - off;
      if (chunk > sizeof(io_buf)) chunk = sizeof(io_buf);
      memcpy(io_buf, payload + off, chunk);
      uint8_t cont = g_wr.downloadCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, io_bb, (int32_t)chunk);
      off += chunk;
      if (!cont) break;
    }
    if (payload_len == 0) {
      g_wr.downloadCallback(&g_bh3_env_ptr, &g_webreq_cls, ptr, io_bb, 0);
    }
  }

  free(decoded);
  free(raw);
}

static void dispatch_void_call(void *obj, Bh3JniId *id, void *arg0, void *arg1, int32_t arg2) {
  static int s_vlog = 0;
  if (id && strcmp(id->name, "invoke") == 0 && strstr(id->cls, "ComboForUnity")) {
    const char *f = (arg0 && ((Bh3JniObj *)arg0)->magic == BH3_JOBJ_MAGIC) ? ((Bh3JniObj *)arg0)->str : "";
    const char *p = (arg1 && ((Bh3JniObj *)arg1)->magic == BH3_JOBJ_MAGIC) ? ((Bh3JniObj *)arg1)->str : "";
    bh3_combo_invoke(f, p, arg2);
    return;
  }
  if (id && strcmp(id->name, "run") == 0 && strstr(id->cls, "UnityWebRequest")) {
    bh3_webreq_run((Bh3JniObj *)obj);
    return;
  }
  if (id && strcmp(id->name, "apply") == 0 && strstr(id->cls, "SharedPreferences")) {
    pref_save_disk();
    return;
  }
  if (id && strcmp(id->name, "recycle") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    if (bo && bo->magic == BH3_JOBJ_MAGIC &&
        strcmp(bo->kind, "android/view/MotionEvent") == 0 && bo->buf_ptr) {
      free(bo->buf_ptr);
      bo->buf_ptr = NULL;
    }
    return;
  }
  if (id && strcmp(id->name, "close") == 0) {
    Bh3JniObj *bo = (Bh3JniObj *)obj;
    if (bo && bo->magic == BH3_JOBJ_MAGIC && bo->stream_fp) {
      fclose(bo->stream_fp);
      bo->stream_fp = NULL;
    }
    return;
  }
  if (id && strcmp(id->name, "sendToTarget") == 0) {
    Bh3JniObj *msg = (Bh3JniObj *)obj;
    hf_log_printf("[jni/handler] sendToTarget(what=%d)\n",
                  (msg && msg->magic == BH3_JOBJ_MAGIC) ? (int)msg->int_val : -1);
    bh3_hq_enqueue(msg);
    return;
  }
  if (id && strcmp(id->name, "postFrameCallback") == 0) {
    static int s_pflog = 0;
    if (s_pflog++ < 5) hf_log_printf("[jni/handler] Choreographer.postFrameCallback(cb=%p)\n", arg0);
    if (arg0) {
      pthread_mutex_lock(&g_hq_mtx);
      bh3_hq_ensure_started_locked();
      g_choreo_cb = (Bh3JniObj *)arg0;
      pthread_cond_signal(&g_hq_cv);
      pthread_mutex_unlock(&g_hq_mtx);
    }
    return;
  }
  if (id && (s_vlog++ < 400 ||
             strstr(id->cls, "miHoYo") || strstr(id->cls, "MoleMole") || strstr(id->cls, "UnityPlayer"))) {
    static int s_bhv = 0;
    if (g_hf_cfg.log_jni && (s_vlog <= 400 || s_bhv++ < 120))
      hf_log_printf("[jni] CallVoid('%s.%s' %s)\n", id->cls, id->name, id->sig);
  }
}
static void jni_CallVoidMethod(void *env, void *obj, void *mid, ...) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL;
  int32_t a2 = 0;
  if (id && strcmp(id->name, "invoke") == 0 && strstr(id->cls, "ComboForUnity")) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    a1 = va_arg(ap, void *);
    a2 = va_arg(ap, int32_t);
    va_end(ap);
  } else if (id && (strcmp(id->name, "postFrameCallback") == 0 ||
                    strcmp(id->name, "runOnUiThread") == 0 ||
                    strcmp(id->name, "sendMessage") == 0)) {
    va_list ap; va_start(ap, mid);
    a0 = va_arg(ap, void *);
    va_end(ap);
  }
  dispatch_void_call(obj, id, a0, a1, a2);
}
static void jni_CallVoidMethodV(void *env, void *obj, void *mid, va_list ap) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL;
  int32_t a2 = 0;
  if (id && strcmp(id->name, "invoke") == 0 && strstr(id->cls, "ComboForUnity")) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    a1 = va_arg(cp, void *);
    a2 = va_arg(cp, int32_t);
    va_end(cp);
  } else if (id && (strcmp(id->name, "postFrameCallback") == 0 ||
                    strcmp(id->name, "runOnUiThread") == 0 ||
                    strcmp(id->name, "sendMessage") == 0)) {
    va_list cp; va_copy(cp, ap);
    a0 = va_arg(cp, void *);
    va_end(cp);
  }
  dispatch_void_call(obj, id, a0, a1, a2);
}
static void jni_CallVoidMethodA(void *env, void *obj, void *mid, const Bh3JValue *args) {
  (void)env;
  Bh3JniId *id = (Bh3JniId *)mid;
  void *a0 = NULL, *a1 = NULL;
  int32_t a2 = 0;
  if (args && id && strcmp(id->name, "invoke") == 0 && strstr(id->cls, "ComboForUnity")) {
    a0 = args[0].l;
    a1 = args[1].l;
    a2 = args[2].i;
  } else if (args && id && (strcmp(id->name, "postFrameCallback") == 0 ||
                            strcmp(id->name, "runOnUiThread") == 0 ||
                            strcmp(id->name, "sendMessage") == 0)) {
    a0 = args[0].l;
  }
  dispatch_void_call(obj, id, a0, a1, a2);
}

static void jni_SetField(void *env, void *obj, void *fid, ...) {
  (void)env; (void)obj; (void)fid;
}
static int64_t jni_ret0(void) { return 0; }

static int32_t vm_GetEnv(void *vm, void **penv, int32_t ver) {
  (void)vm; (void)ver;
  if (penv) *penv = &g_bh3_env_ptr;
  return 0;
}
static int32_t vm_AttachCurrentThread(void *vm, void **penv, void *args) {
  (void)vm; (void)args;
  if (penv) *penv = &g_bh3_env_ptr;
  return 0;
}
static int32_t vm_DetachCurrentThread(void *vm) { (void)vm; return 0; }

static int32_t jni_UnregisterNatives(void *env, void *cls) {
  (void)env; (void)cls;
  return 0;
}

static void init_jni_tables(void) {
  REG_JNI_U(0) REG_JNI_U(1) REG_JNI_U(2) REG_JNI_U(3) REG_JNI_U(4)
  REG_JNI_U(5) REG_JNI_U(6) REG_JNI_U(7) REG_JNI_U(8) REG_JNI_U(9)
  REG_JNI_U10(1)  REG_JNI_U10(2)  REG_JNI_U10(3)  REG_JNI_U10(4)  REG_JNI_U10(5)
  REG_JNI_U10(6)  REG_JNI_U10(7)  REG_JNI_U10(8)  REG_JNI_U10(9)  REG_JNI_U10(10)
  REG_JNI_U10(11) REG_JNI_U10(12) REG_JNI_U10(13) REG_JNI_U10(14) REG_JNI_U10(15)
  REG_JNI_U10(16) REG_JNI_U10(17) REG_JNI_U10(18) REG_JNI_U10(19) REG_JNI_U10(20)
  REG_JNI_U10(21) REG_JNI_U10(22)
  REG_JNI_U(230) REG_JNI_U(231) REG_JNI_U(232) REG_JNI_U(233) REG_JNI_U(234) REG_JNI_U(235)

  bh3_jni_env_table[4]   = (void *)jni_GetVersion;
  bh3_jni_env_table[6]   = (void *)jni_FindClass;
  bh3_jni_env_table[7]   = (void *)jni_FromReflectedMethod;
  bh3_jni_env_table[8]   = (void *)jni_FromReflectedField;
  bh3_jni_env_table[9]   = (void *)jni_ToReflectedMethod;
  bh3_jni_env_table[10]  = (void *)jni_GetSuperclass;
  bh3_jni_env_table[11]  = (void *)jni_IsAssignableFrom;
  bh3_jni_env_table[12]  = (void *)jni_ToReflectedField;
  bh3_jni_env_table[13]  = (void *)jni_Throw;
  bh3_jni_env_table[14]  = (void *)jni_ThrowNew;
  bh3_jni_env_table[15]  = (void *)jni_ExceptionOccurred;
  bh3_jni_env_table[16]  = (void *)jni_ExceptionDescribe;
  bh3_jni_env_table[17]  = (void *)jni_ExceptionClear;
  bh3_jni_env_table[19]  = (void *)jni_PushLocalFrame;
  bh3_jni_env_table[20]  = (void *)jni_PopLocalFrame;
  bh3_jni_env_table[21]  = (void *)jni_NewGlobalRef;
  bh3_jni_env_table[22]  = (void *)jni_DeleteGlobalRef;
  bh3_jni_env_table[23]  = (void *)jni_DeleteLocalRef;
  bh3_jni_env_table[24]  = (void *)jni_IsSameObject;
  bh3_jni_env_table[25]  = (void *)jni_NewLocalRef;
  bh3_jni_env_table[26]  = (void *)jni_EnsureLocalCapacity;
  bh3_jni_env_table[27]  = (void *)jni_AllocObject;
  bh3_jni_env_table[28]  = (void *)jni_NewObject;
  bh3_jni_env_table[29]  = (void *)jni_NewObjectV;
  bh3_jni_env_table[30]  = (void *)jni_NewObjectA;
  bh3_jni_env_table[31]  = (void *)jni_GetObjectClass;
  bh3_jni_env_table[32]  = (void *)jni_IsInstanceOf;
  bh3_jni_env_table[33]  = (void *)jni_GetMethodID;
  bh3_jni_env_table[34]  = (void *)jni_CallObjectMethod;
  bh3_jni_env_table[35]  = (void *)jni_CallObjectMethodV;
  bh3_jni_env_table[36]  = (void *)jni_CallObjectMethodA;
  bh3_jni_env_table[37]  = (void *)jni_CallBoolMethod;
  bh3_jni_env_table[38]  = (void *)jni_CallBoolMethodV;
  bh3_jni_env_table[39]  = (void *)jni_CallBoolMethodA;
  bh3_jni_env_table[49]  = (void *)jni_CallIntMethod;
  bh3_jni_env_table[50]  = (void *)jni_CallIntMethodV;
  bh3_jni_env_table[51]  = (void *)jni_CallIntMethodA;
  bh3_jni_env_table[52]  = (void *)jni_CallLongMethod;
  bh3_jni_env_table[53]  = (void *)jni_CallLongMethodV;
  bh3_jni_env_table[54]  = (void *)jni_CallLongMethodA;
  bh3_jni_env_table[55]  = (void *)jni_CallFloatMethod;
  bh3_jni_env_table[56]  = (void *)jni_CallFloatMethodV;
  bh3_jni_env_table[57]  = (void *)jni_CallFloatMethodA;
  bh3_jni_env_table[61]  = (void *)jni_CallVoidMethod;
  bh3_jni_env_table[62]  = (void *)jni_CallVoidMethodV;
  bh3_jni_env_table[63]  = (void *)jni_CallVoidMethodA;
  bh3_jni_env_table[94]  = (void *)jni_GetFieldID;
  bh3_jni_env_table[95]  = (void *)jni_GetObjectField;
  bh3_jni_env_table[96]  = (void *)jni_GetBoolField;
  bh3_jni_env_table[100] = (void *)jni_GetIntField;
  bh3_jni_env_table[101] = (void *)jni_GetLongField;
  bh3_jni_env_table[102] = (void *)jni_GetFloatField;
  for (int s = 104; s <= 112; s++) bh3_jni_env_table[s] = (void *)jni_SetField;
  bh3_jni_env_table[113] = (void *)jni_GetStaticMethodID;
  bh3_jni_env_table[114] = (void *)jni_CallStaticObjectMethod;
  bh3_jni_env_table[115] = (void *)jni_CallStaticObjectMethodV;
  bh3_jni_env_table[116] = (void *)jni_CallStaticObjectMethodA;
  bh3_jni_env_table[117] = (void *)jni_CallBoolMethod;
  bh3_jni_env_table[118] = (void *)jni_CallBoolMethodV;
  bh3_jni_env_table[119] = (void *)jni_CallBoolMethodA;
  bh3_jni_env_table[129] = (void *)jni_CallStaticIntMethod;
  bh3_jni_env_table[130] = (void *)jni_CallStaticIntMethodV;
  bh3_jni_env_table[131] = (void *)jni_CallStaticIntMethodA;
  bh3_jni_env_table[141] = (void *)jni_CallVoidMethod;
  bh3_jni_env_table[142] = (void *)jni_CallVoidMethodV;
  bh3_jni_env_table[143] = (void *)jni_CallVoidMethodA;
  bh3_jni_env_table[144] = (void *)jni_GetFieldID;
  bh3_jni_env_table[145] = (void *)jni_GetObjectField;
  bh3_jni_env_table[146] = (void *)jni_GetBoolField;
  bh3_jni_env_table[150] = (void *)jni_GetIntField;
  bh3_jni_env_table[151] = (void *)jni_GetLongField;
  bh3_jni_env_table[152] = (void *)jni_GetFloatField;
  for (int s = 154; s <= 162; s++) bh3_jni_env_table[s] = (void *)jni_SetField;
  bh3_jni_env_table[164] = (void *)jni_GetStringLength;
  bh3_jni_env_table[165] = (void *)jni_GetStringChars;
  bh3_jni_env_table[166] = (void *)jni_ReleaseStringChars;
  bh3_jni_env_table[167] = (void *)jni_NewStringUTF;
  bh3_jni_env_table[168] = (void *)jni_GetStringUTFLength;
  bh3_jni_env_table[169] = (void *)jni_GetStringUTFChars;
  bh3_jni_env_table[170] = (void *)jni_ReleaseStringUTFChars;
  bh3_jni_env_table[171] = (void *)jni_GetArrayLength;
  bh3_jni_env_table[172] = (void *)jni_NewObjectArray;
  bh3_jni_env_table[173] = (void *)jni_GetObjectArrayElement;
  bh3_jni_env_table[174] = (void *)jni_SetObjectArrayElement;
  bh3_jni_env_table[176] = (void *)jni_NewByteArray;
  bh3_jni_env_table[179] = (void *)jni_NewIntArray;
  bh3_jni_env_table[184] = (void *)jni_GetByteArrayElements;
  bh3_jni_env_table[187] = (void *)jni_GetIntArrayElements;
  bh3_jni_env_table[192] = (void *)jni_ReleaseByteArrayElements;
  bh3_jni_env_table[195] = (void *)jni_ReleaseIntArrayElements;
  bh3_jni_env_table[200] = (void *)jni_GetByteArrayRegion;
  bh3_jni_env_table[203] = (void *)jni_GetIntArrayRegion;
  bh3_jni_env_table[208] = (void *)jni_SetByteArrayRegion;
  bh3_jni_env_table[211] = (void *)jni_SetIntArrayRegion;
  bh3_jni_env_table[215] = (void *)jni_RegisterNatives;
  bh3_jni_env_table[216] = (void *)jni_UnregisterNatives;
  bh3_jni_env_table[219] = (void *)jni_GetJavaVM;
  bh3_jni_env_table[220] = (void *)jni_GetStringRegion;
  bh3_jni_env_table[221] = (void *)jni_GetStringUTFRegion;
  bh3_jni_env_table[222] = (void *)jni_GetPrimitiveArrayCritical;
  bh3_jni_env_table[223] = (void *)jni_ReleasePrimitiveArrayCritical;
  bh3_jni_env_table[224] = (void *)jni_GetStringCritical;
  bh3_jni_env_table[225] = (void *)jni_ReleaseStringCritical;
  bh3_jni_env_table[226] = (void *)jni_NewWeakGlobalRef;
  bh3_jni_env_table[227] = (void *)jni_DeleteWeakGlobalRef;
  bh3_jni_env_table[228] = (void *)jni_ExceptionCheck;
  bh3_jni_env_table[229] = (void *)jni_NewDirectByteBuffer;
  bh3_jni_env_table[230] = (void *)jni_GetDirectBufferAddress;
  bh3_jni_env_table[231] = (void *)jni_GetDirectBufferCapacity;
  bh3_jni_env_table[232] = (void *)jni_GetObjectRefType;

  bh3_jvm_table[0] = NULL;
  bh3_jvm_table[1] = NULL;
  bh3_jvm_table[2] = NULL;
  bh3_jvm_table[3] = (void *)jni_ret0;
  bh3_jvm_table[4] = (void *)vm_AttachCurrentThread;
  bh3_jvm_table[5] = (void *)vm_DetachCurrentThread;
  bh3_jvm_table[6] = (void *)vm_GetEnv;
  bh3_jvm_table[7] = (void *)vm_AttachCurrentThread;
}

extern void bh3_gc_set_il2cpp_region(uintptr_t base, size_t size);

static int load_one(HfSoModule *mod, const char *filename, int run_ctors) {
  char path[640];
  char rel[128];
  snprintf(rel, sizeof(rel), "lib/%s", filename);
  if (hf_root_path(path, sizeof(path), rel) != 0) return -1;
  FILE *fp = fopen(path, "rb");
  if (!fp) {
    hf_log_printf("[boot] skip missing %s\n", path);
    return -1;
  }
  fclose(fp);
  int rc = hf_so_load_and_map(mod, path, filename);
  if (rc != 0) {
    hf_log_printf("[boot/ERR] hf_so_load_and_map(%s) failed rc=%d\n", filename, rc);
    return rc;
  }
  if (run_ctors) hf_so_run_init_array(mod);
  return 0;
}

int bh3_unity_preload_and_boot(void) {
  hf_install_bionic_tls(g_bh3_main_tls);
  hf_gc_register_thread(pthread_self());

  if (apkfs_init(hf_root_dir())) {
    hf_log_printf("[apkfs] Ready: %u entries, %.1f MB\n",
                  (unsigned)apkfs_entry_count(),
                  (double)apkfs_archive_size() / (1024.0 * 1024.0));
  }

  hf_ndk_init();
  init_jni_tables();
  setenv("LD_LIBRARY_PATH", kNativeLibDir, 1);

  hf_log_printf("[boot] === Loading Honkai Impact 3rd ARM64 modules ===\n");
  load_one(&g_mod_anort, "libanort.so", 0);
  if (load_one(&g_mod_il2cpp, "libil2cpp.so", 0) != 0) return -1;
  bh3_gc_set_il2cpp_region(g_mod_il2cpp.load_virtbase, g_mod_il2cpp.load_size);
  if (load_one(&g_mod_unity, "libunity.so", 0) != 0) return -2;
  load_one(&g_mod_asset,     "libassetnativeplugin.so", 0);
  load_one(&g_mod_mhycrypto, "libMHYComboCrypto.so", 0);
  load_one(&g_mod_astro,     "libastrolabe-crypto.so", 0);
  load_one(&g_mod_enet,      "libenet.so", 0);
  load_one(&g_mod_wwise,     "libAkSoundEngine.so", 0);
  load_one(&g_mod_cri,       "libcri_ware_unity.so", 0);
  load_one(&g_mod_vpx,       "libcri_mana_vpx.so", 0);
  load_one(&g_mod_ulua,      "libulua.so", 0);
  load_one(&g_mod_tersafe2,  "libtersafe2.so", 0);

  if (g_mod_il2cpp.finalized) hf_so_run_init_array(&g_mod_il2cpp);
  if (g_mod_unity.finalized)  hf_so_run_init_array(&g_mod_unity);
  if (g_mod_asset.finalized)  hf_so_run_init_array(&g_mod_asset);
  if (g_mod_enet.finalized)   hf_so_run_init_array(&g_mod_enet);
  if (g_mod_vpx.finalized)    hf_so_run_init_array(&g_mod_vpx);
  if (g_mod_wwise.finalized)  hf_so_run_init_array(&g_mod_wwise);
  if (g_mod_ulua.finalized) {
    hf_so_set_exec_mmap_mode(1);
    hf_so_run_init_array(&g_mod_ulua);
    hf_so_set_exec_mmap_mode(0);
    hf_log_printf("[boot] libulua post-init: MsPd=%p glIb=%p\n",
                  hf_so_symbol(&g_mod_ulua, "MsPdNoCVd0YqDkXXI6K"),
                  hf_so_symbol(&g_mod_ulua, "glIbc0xgLxH2Y"));
    hf_log_flush_all();
  }
  if (g_mod_tersafe2.finalized) {
    hf_so_set_exec_mmap_mode(1);
    hf_so_run_init_array(&g_mod_tersafe2);
    hf_so_set_exec_mmap_mode(0);
    hf_log_printf("[boot] libtersafe2 post-init: ioctl=%p init_ex=%p\n",
                  hf_so_symbol(&g_mod_tersafe2, "tp2_sdk_ioctl"),
                  hf_so_symbol(&g_mod_tersafe2, "tp2_sdk_init_ex"));
    hf_log_flush_all();
  }

  typedef int32_t (*JniOnLoadFn)(void *vm, void *reserved);
  JniOnLoadFn unity_on_load = (JniOnLoadFn)hf_so_symbol(&g_mod_unity, "JNI_OnLoad");
  if (!unity_on_load) return -3;
  int32_t jver = unity_on_load(&g_bh3_jvm_ptr, NULL);
  hf_log_printf("[boot] libunity.so JNI_OnLoad returned 0x%x!\n", (unsigned)jver);
  if (g_mod_cri.finalized) {
    JniOnLoadFn cri_on_load = (JniOnLoadFn)hf_so_symbol(&g_mod_cri, "JNI_OnLoad");
    if (cri_on_load) {
      int32_t cv = cri_on_load(&g_bh3_jvm_ptr, NULL);
      hf_log_printf("[boot] libcri_ware_unity.so JNI_OnLoad returned 0x%x!\n", (unsigned)cv);
    }
  }
  if (g_mod_wwise.finalized) {
    JniOnLoadFn wwise_on_load = (JniOnLoadFn)hf_so_symbol(&g_mod_wwise, "JNI_OnLoad");
    if (wwise_on_load) {
      int32_t wv = wwise_on_load(&g_bh3_jvm_ptr, NULL);
      hf_log_printf("[boot] libAkSoundEngine.so JNI_OnLoad returned 0x%x!\n", (unsigned)wv);
    }
  }
  if (g_mod_tersafe2.finalized) {
    JniOnLoadFn ts_on_load = (JniOnLoadFn)hf_so_symbol(&g_mod_tersafe2, "JNI_OnLoad");
    if (ts_on_load) {
      int32_t tv = ts_on_load(&g_bh3_jvm_ptr, NULL);
      hf_log_printf("[boot] libtersafe2.so JNI_OnLoad returned 0x%x!\n", (unsigned)tv);
    }
  }
  hf_log_flush_all();

  /* Drive Unity 2017.4.18f1 startup lifecycle */
  if (g_up.initJni) {
    hf_log_printf("[unity] Calling initJni(ctx)...\n"); hf_log_flush_all();
    g_up.initJni(&g_bh3_env_ptr, &g_unity_obj, &g_ctx_obj);
  }
  if (g_up.initWebRequest) {
    hf_log_printf("[unity] Calling nativeInitWebRequest(UnityWebRequest)...\n"); hf_log_flush_all();
    g_up.initWebRequest(&g_bh3_env_ptr, &g_unity_obj, &g_webreq_cls);
    hf_log_printf("[web] UnityWebRequest callbacks captured=%d\n", g_wr.captured);
    hf_log_flush_all();
  }
  if (g_up.recreateGfx) {
    hf_log_printf("[unity] Calling nativeRecreateGfxState(0, surface)...\n"); hf_log_flush_all();
    g_up.recreateGfx(&g_bh3_env_ptr, &g_unity_obj, 0, &g_surface_obj);
  }
  if (g_up.resume) {
    hf_log_printf("[unity] Calling nativeResume()...\n"); hf_log_flush_all();
    g_up.resume(&g_bh3_env_ptr, &g_unity_obj);
  }
  if (g_up.focusChanged) {
    hf_log_printf("[unity] Calling nativeFocusChanged(1)...\n"); hf_log_flush_all();
    g_up.focusChanged(&g_bh3_env_ptr, &g_unity_obj, 1);
  }
  g_up.started = (g_up.render != NULL);
  hf_log_printf("[unity] Lifecycle started=%d (render=%p)\n", g_up.started, (void *)g_up.render);
  hf_log_flush_all();
  return 0;
}

static volatile uint32_t g_render_cnt = 0;
static volatile int g_wd_stop = 0;
static pthread_t g_wd_thr;
static volatile int g_low_mem_requested = 0;
static uint64_t g_last_low_mem_tick = 0;

void hf_ue4_notify_low_memory(void) {
  __atomic_store_n(&g_low_mem_requested, 1, __ATOMIC_RELEASE);
}

extern void hf_io_get_stats(uint64_t *reads, uint64_t *bytes);

static void *bh3_watchdog_fn(void *arg) {
  (void)arg;
  hf_gc_register_thread(pthread_self());
  for (int s = 1; s <= 60 && !g_wd_stop; s++) {
    svcSleepThread(1000000000ULL);
    if (g_wd_stop) break;
    if (s % 5 == 0 && s <= 30) {
      char dsum[192];
      dkgles_get_diag_summary(dsum, sizeof(dsum));
      uint64_t io_rd = 0, io_b = 0;
      hf_io_get_stats(&io_rd, &io_b);
      hf_log_printf("[watchdog] tick=%d render_cnt=%u io=[rd=%llu mb=%.1f] dk=[%s]\n",
                    s / 5, (unsigned)g_render_cnt,
                    (unsigned long long)io_rd, (double)io_b / (1024.0 * 1024.0), dsum);
      hf_dump_thread_waits();
      hf_log_flush_all();
    }
  }
  hf_gc_unregister_thread(pthread_self());
  return NULL;
}

int bh3_unity_step_frame(void) {
  if (!g_up.started || !g_up.render) return 0;
  uint32_t f = g_render_cnt;
  if (f == 0) {
    hf_set_game_thread_info((uintptr_t)pthread_self(), g_mod_unity.load_virtbase);
    pthread_create(&g_wd_thr, NULL, bh3_watchdog_fn, NULL);
  }
  if (f < 5 || (f % 60 == 0)) {
    hf_log_printf("[unity] nativeRender() #%u\n", (unsigned)f);
    if (f < 5) hf_log_flush_all();
  }
  bh3_drain_unity_msgs();
  int did_low_mem = 0;
  if (g_up.lowMemory && __atomic_exchange_n(&g_low_mem_requested, 0, __ATOMIC_ACQ_REL)) {
    u64 now_t = armGetSystemTick();
    if (g_last_low_mem_tick == 0 || armTicksToNs(now_t - g_last_low_mem_tick) >= 15000000000ULL) {
      g_last_low_mem_tick = now_t;
      hf_log_printf("[unity] Calling nativeLowMemory() at frame=%u\n", (unsigned)f);
      hf_log_flush_all();
      g_up.lowMemory(&g_bh3_env_ptr, &g_unity_obj);
      did_low_mem = 1;
    }
  }
  bh3_gc_safepoint_collect(f, did_low_mem);
  g_render_cnt = f + 1;
  return (int)g_up.render(&g_bh3_env_ptr, &g_unity_obj);
}

void bh3_unity_inject_touch(int action, int count, const int *ids, const float *xs, const float *ys) {
  if (!g_up.started || !g_up.injectEvent || count <= 0 || !ids || !xs || !ys) return;
  if (count > 10) count = 10;
  static int64_t s_down_time_ms = 0;
  int64_t now_ms = (int64_t)(armTicksToNs(armGetSystemTick()) / 1000000ULL);
  if ((action & 0xFF) == 0 || s_down_time_ms == 0) s_down_time_ms = now_ms;

  Bh3MotionEvent ev;
  memset(&ev, 0, sizeof(ev));
  ev.action = action;
  ev.source = 0x1002; /* InputDevice.SOURCE_TOUCHSCREEN */
  ev.device_id = 1;
  ev.pointer_count = count;
  ev.event_time_ms = now_ms;
  ev.down_time_ms = s_down_time_ms;
  for (int i = 0; i < count; i++) {
    ev.pointer_id[i] = ids[i];
    ev.x[i] = xs[i];
    ev.y[i] = ys[i];
  }

  Bh3JniObj mo;
  memset(&mo, 0, sizeof(mo));
  mo.magic = BH3_JOBJ_MAGIC;
  snprintf(mo.kind, sizeof(mo.kind), "android/view/MotionEvent");
  mo.buf_ptr = &ev;

  uint8_t handled = g_up.injectEvent(&g_bh3_env_ptr, &g_unity_obj, &mo);
  static int s_tlog = 0;
  if (s_tlog++ < 30) {
    hf_log_printf("[input] inject_touch(act=0x%x cnt=%d p0=(%.0f,%.0f)) -> handled=%u\n",
                  action, count, xs[0], ys[0], (unsigned)handled);
    hf_log_flush_all();
  }
}

void bh3_unity_shutdown(void) {
  g_wd_stop = 1;
  if (g_up.done) g_up.done(&g_bh3_env_ptr, &g_unity_obj);
  pthread_mutex_lock(&g_hq_mtx);
  g_hq_stop = 1;
  pthread_cond_broadcast(&g_hq_cv);
  pthread_mutex_unlock(&g_hq_mtx);
  hf_so_unload_all();
}
