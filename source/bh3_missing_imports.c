/* bh3_missing_imports.c -- Additional Bionic/NDK/libanort symbols required by
 * Honkai Impact 3rd v7.0 core .so libraries (from M1 undef_matrix diff). */
#include "bh3_vloop.h"
#include "hf_log.h"
#include "libc_shim.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <zlib.h>

/* g_acf_array / g_aco_array are provided by real libanort.so */

/* ---- Generic safe stubs ---- */
static int bh3_ret0(void) { return 0; }
static int bh3_ret1(void) { return 1; }
static int64_t bh3_ret_neg1(void) { return -1LL; }
static void *bh3_ret_null(void) { return NULL; }
static int bh3_ret_neg1_unused __attribute__((unused));
static void *bh3_memmem(const void *hay, size_t hlen, const void *ndl, size_t nlen) {
  if (nlen == 0) return (void *)hay;
  if (!hay || !ndl || hlen < nlen) return NULL;
  const uint8_t *h = (const uint8_t *)hay;
  const uint8_t *n = (const uint8_t *)ndl;
  for (size_t i = 0; i <= hlen - nlen; i++) {
    if (h[i] == n[0] && memcmp(h + i, n, nlen) == 0) return (void *)(h + i);
  }
  return NULL;
}
static void bh3_srandom(unsigned int seed) { srand(seed); }

static int bh3_getpagesize(void) { return 4096; }
static uint32_t bh3_arc4random(void) {
  uint32_t v = 0;
  randomGet(&v, sizeof(v));
  return v;
}
static int bh3_getentropy(void *buf, size_t len) {
  if (!buf) return -1;
  randomGet(buf, len);
  return 0;
}

/* ---- Android log wrappers ---- */
extern volatile int g_bh3_in_combat_hud;

static void bh3_track_combat_hud_msg(const char *msg) {
  if (!msg || !msg[0]) return;
  if (strstr(msg, "InLevelMainPageContext:StartUp") ||
      strstr(msg, "InLevelMainPageContext:SetupView") ||
      strstr(msg, "MonoInLevelUICanvas:Start")) {
    if (!g_bh3_in_combat_hud) {
      g_bh3_in_combat_hud = 1;
      hf_log_printf("[hud] in_combat_hud=1\n");
    }
  } else if (strstr(msg, "InLevelPauseDialogContext") ||
             strstr(msg, "LevelResult") ||
             strstr(msg, "LevelWin") ||
             strstr(msg, "LevelEnd") ||
             strstr(msg, "StageEnd") ||
             strstr(msg, "Victory") ||
             strstr(msg, "WinPage") ||
             strstr(msg, "Settlement") ||
             strstr(msg, "WorldMapPageContext") ||
             (strstr(msg, "MainPageContext") && !strstr(msg, "InLevel"))) {
    if (g_bh3_in_combat_hud) {
      g_bh3_in_combat_hud = 0;
      hf_log_printf("[hud] in_combat_hud=0\n");
    }
  }
}

static int bh3_android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
  char buf[768];
  vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
  bh3_track_combat_hud_msg(buf);
  hf_log_printf("[A/%s(%d)] %s\n", tag ? tag : "?", prio, buf);
  return 0;
}
static int bh3_android_log_write(int prio, const char *tag, const char *text) {
  bh3_track_combat_hud_msg(text);
  hf_log_printf("[A/%s(%d)] %s\n", tag ? tag : "?", prio, text ? text : "");
  return 0;
}

/* ---- ASensor* & ALooper* stubs (Switch has no Android sensor queue) ---- */
static int g_dummy_sensor_mgr = 1;
static void *bh3_sensor_mgr(void) { return &g_dummy_sensor_mgr; }
static const char *bh3_sensor_name(const void *s) { (void)s; return "SwitchIMU"; }
static const char *bh3_sensor_vendor(const void *s) { (void)s; return "Nintendo"; }
static float bh3_sensor_res(const void *s) { (void)s; return 0.01f; }
static int bh3_sensor_min_delay(const void *s) { (void)s; return 10000; }

/* ---- Locale-suffixed ctype/string helpers (ignore locale_t on Switch) ---- */
static int bh3_isdigit_l(int c, void *l) { (void)l; return isdigit(c); }
static int bh3_islower_l(int c, void *l) { (void)l; return islower(c); }
static int bh3_isupper_l(int c, void *l) { (void)l; return isupper(c); }
static int bh3_isxdigit_l(int c, void *l) { (void)l; return isxdigit(c); }
static int bh3_tolower_l(int c, void *l) { (void)l; return tolower(c); }
static int bh3_toupper_l(int c, void *l) { (void)l; return toupper(c); }
static int bh3_iswalpha_l(wint_t c, void *l) { (void)l; return iswalpha(c); }
static int bh3_iswblank_l(wint_t c, void *l) { (void)l; return iswblank(c); }
static int bh3_iswcntrl_l(wint_t c, void *l) { (void)l; return iswcntrl(c); }
static int bh3_iswdigit_l(wint_t c, void *l) { (void)l; return iswdigit(c); }
static int bh3_iswlower_l(wint_t c, void *l) { (void)l; return iswlower(c); }
static int bh3_iswprint_l(wint_t c, void *l) { (void)l; return iswprint(c); }
static int bh3_iswpunct_l(wint_t c, void *l) { (void)l; return iswpunct(c); }
static int bh3_iswspace_l(wint_t c, void *l) { (void)l; return iswspace(c); }
static int bh3_iswupper_l(wint_t c, void *l) { (void)l; return iswupper(c); }
static int bh3_iswxdigit_l(wint_t c, void *l) { (void)l; return iswxdigit(c); }
static wint_t bh3_towlower_l(wint_t c, void *l) { (void)l; return towlower(c); }
static wint_t bh3_towupper_l(wint_t c, void *l) { (void)l; return towupper(c); }
static int bh3_strcoll_l(const char *a, const char *b, void *l) { (void)l; return strcmp(a ? a : "", b ? b : ""); }
static size_t bh3_strxfrm_l(char *dst, const char *src, size_t n, void *l) {
  (void)l;
  if (!src) return 0;
  size_t len = strlen(src);
  if (dst && n > 0) {
    size_t cp = len < n - 1 ? len : n - 1;
    memcpy(dst, src, cp);
    dst[cp] = '\0';
  }
  return len;
}
static size_t bh3_strftime_l(char *s, size_t max, const char *fmt, const struct tm *tm, void *l) {
  (void)l;
  return strftime(s, max, fmt, tm);
}
static int bh3_wcscoll_l(const wchar_t *a, const wchar_t *b, void *l) { (void)l; return wcscmp(a, b); }
static size_t bh3_wcsxfrm_l(wchar_t *d, const wchar_t *s, size_t n, void *l) { (void)l; return wcsxfrm(d, s, n); }

/* ---- Bionic _ctype_ table (257 bytes) ---- */
static const uint8_t kBionicCtype[257] = { 0 };

/* ---- pthread_attr / stack / sem_getvalue ---- */
static int bh3_pthread_attr_getstack(const void *attr, void **stackaddr, size_t *stacksize) {
  (void)attr;
  if (stackaddr) *stackaddr = NULL;
  if (stacksize) *stacksize = 4u * 1024u * 1024u;
  return 0;
}
static int bh3_pthread_attr_getstacksize(const void *attr, size_t *stacksize) {
  return hf_pthread_attr_getstacksize(attr, stacksize);
}
static int bh3_pthread_attr_setschedparam(void *attr, const void *param) {
  return hf_pthread_attr_setschedparam(attr, param);
}
static int bh3_setenv(const char *name, const char *val, int overwrite) {
  return setenv(name, val, overwrite);
}
static int bh3_madvise(void *addr, size_t len, int advice) {
  (void)addr; (void)len; (void)advice;
  return 0;
}
static long bh3_lrand48(void) { return (long)(bh3_arc4random() & 0x7FFFFFFFu); }
static void bh3_srand48(long s) { (void)s; }
static long bh3_random(void) { return (long)(bh3_arc4random() & 0x7FFFFFFFu); }
static void *bh3_op_new(size_t sz) { return malloc(sz ? sz : 1); }
static void bh3_op_del(void *p) { free(p); }
static int bh3_cxa_guard_acquire(uint64_t *guard) {
  if (!guard) return 0;
  if (*(uint8_t *)guard != 0) return 0;
  return 1;
}
static void bh3_cxa_guard_release(uint64_t *guard) {
  if (guard) *(uint8_t *)guard = 1;
}
static const char *bh3_strcasestr(const char *hay, const char *needle) {
  if (!hay || !needle) return NULL;
  if (!needle[0]) return hay;
  size_t nl = strlen(needle);
  for (; *hay; hay++) {
    if (strncasecmp(hay, needle, nl) == 0) return hay;
  }
  return NULL;
}
static int bh3_settimeofday(const void *tv, const void *tz) { (void)tv; (void)tz; return 0; }

/* ---- Python 3.11 / OpenSSL / SQLite3 helpers ---- */
extern int hf_pipe(int fds[2]);
static int64_t bh3_ret_enosys(void) { errno = 38 /* Bionic ENOSYS */; return -1LL; }
static int bh3_pipe2(int fds[2], int flags) {
  int rc = hf_pipe(fds);
  if (rc == 0 && (flags & 0x800 /* O_NONBLOCK */)) {
    hf_fcntl(fds[0], 4 /* F_SETFL */, 0x800);
    hf_fcntl(fds[1], 4 /* F_SETFL */, 0x800);
  }
  return rc;
}
static int bh3_dup3(int oldfd, int newfd, int flags) {
  (void)flags;
  return hf_dup2(oldfd, newfd);
}
static int bh3_accept4(int fd, void *addr, unsigned *addrlen, int flags) {
  int nfd = hf_accept(fd, addr, addrlen);
  if (nfd >= 0 && (flags & 0x800 /* SOCK_NONBLOCK */) && bh3_vloop_is_fd(nfd)) {
    bh3_vloop_set_nonblock(nfd, 1);
  }
  return nfd;
}
struct Bh3Iovec { void *iov_base; size_t iov_len; };
static ssize_t bh3_preadv(int fd, const struct Bh3Iovec *iov, int iovcnt, off_t off) {
  if (!iov || iovcnt < 0) return -1;
  ssize_t total = 0;
  for (int i = 0; i < iovcnt; i++) {
    if (!iov[i].iov_len) continue;
    ssize_t n = hf_pread(fd, iov[i].iov_base, iov[i].iov_len, off + total);
    if (n < 0) return total > 0 ? total : -1;
    total += n;
    if ((size_t)n < iov[i].iov_len) break;
  }
  return total;
}
static ssize_t bh3_pwritev(int fd, const struct Bh3Iovec *iov, int iovcnt, off_t off) {
  if (!iov || iovcnt < 0) return -1;
  ssize_t total = 0;
  for (int i = 0; i < iovcnt; i++) {
    if (!iov[i].iov_len) continue;
    ssize_t n = hf_pwrite(fd, iov[i].iov_base, iov[i].iov_len, off + total);
    if (n < 0) return total > 0 ? total : -1;
    total += n;
    if ((size_t)n < iov[i].iov_len) break;
  }
  return total;
}
static int bh3_eventfd_read(int fd, uint64_t *val) {
  return (hf_read(fd, val, 8) == 8) ? 0 : -1;
}
static int bh3_eventfd_write(int fd, uint64_t val) {
  return (hf_write(fd, &val, 8) == 8) ? 0 : -1;
}
static const char *bh3_strsignal(int sig) {
  static char buf[24];
  snprintf(buf, sizeof(buf), "signal %d", sig);
  return buf;
}
struct Bh3IfNameIndex { unsigned if_index; char *if_name; };
static struct Bh3IfNameIndex g_bh3_ifni[2] = { { 1, "lo" }, { 0, NULL } };
static struct Bh3IfNameIndex *bh3_if_nameindex(void) { return g_bh3_ifni; }
static void bh3_if_freenameindex(void *p) { (void)p; }
static int bh3_utimes(const char *p, const void *tv) { (void)p; (void)tv; return 0; }
static int bh3_lockf(int fd, int cmd, off_t len) { (void)fd; (void)cmd; (void)len; return 0; }

/* ---- AAsset_getLength64 / ANativeWindow_fromSurface / ALooper_forThread ---- */
#include "android_ndk_shim.h"

static int64_t bh3_AAsset_getLength64(void *asset) {
  typedef long (*FnLen)(void *);
  static FnLen s_fn = NULL;
  if (!s_fn) s_fn = (FnLen)hf_ndk_resolve("AAsset_getLength");
  return s_fn ? (int64_t)s_fn(asset) : 0;
}
static void *bh3_ANativeWindow_fromSurface(void *env, void *surface) {
  (void)env; (void)surface;
  return hf_ndk_get_native_window();
}
static void *bh3_ALooper_forThread(void) {
  typedef void *(*FnPrep)(int);
  static FnPrep s_fn = NULL;
  if (!s_fn) s_fn = (FnPrep)hf_ndk_resolve("ALooper_prepare");
  return s_fn ? s_fn(0) : NULL;
}

static void *bh3_bionic_stdin  = &hf_bionic_sF[0];
static void *bh3_bionic_stdout = &hf_bionic_sF[1];
static void *bh3_bionic_stderr = &hf_bionic_sF[2];

struct Bh3SymEntry { const char *name; void *addr; };

static const struct Bh3SymEntry kBh3ExtraImports[] = {
  { "_Znwm", (void *)bh3_op_new },
  { "_Znam", (void *)bh3_op_new },
  { "_ZdlPv", (void *)bh3_op_del },
  { "_ZdaPv", (void *)bh3_op_del },
  { "__cxa_guard_acquire", (void *)bh3_cxa_guard_acquire },
  { "__cxa_guard_release", (void *)bh3_cxa_guard_release },
  { "random", (void *)bh3_random },
  { "strcasestr", (void *)bh3_strcasestr },
  { "settimeofday", (void *)bh3_settimeofday },
  { "__android_log_vprint", (void *)bh3_android_log_vprint },
  { "__android_log_write", (void *)bh3_android_log_write },
  { "__google_potentially_blocking_region_begin", (void *)bh3_ret0 },
  { "__google_potentially_blocking_region_end", (void *)bh3_ret0 },
  { "__register_atfork", (void *)bh3_ret0 },
  { "_ctype_", (void *)kBionicCtype },
  { "arc4random", (void *)bh3_arc4random },
  { "getentropy", (void *)bh3_getentropy },
  { "getpagesize", (void *)bh3_getpagesize },
  { "gethostbyname_r", (void *)bh3_ret_neg1 },
  { "getpwuid_r", (void *)bh3_ret_neg1 },
  { "execl", (void *)bh3_ret_neg1 },
  { "flock", (void *)bh3_ret0 },
  { "fscanf", (void *)fscanf },
  { "inotify_init", (void *)bh3_ret_neg1 },
  { "inotify_add_watch", (void *)bh3_ret_neg1 },
  { "isdigit", (void *)isdigit },
  { "isdigit_l", (void *)bh3_isdigit_l },
  { "islower_l", (void *)bh3_islower_l },
  { "isupper_l", (void *)bh3_isupper_l },
  { "isxdigit_l", (void *)bh3_isxdigit_l },
  { "iswalpha_l", (void *)bh3_iswalpha_l },
  { "iswblank_l", (void *)bh3_iswblank_l },
  { "iswcntrl_l", (void *)bh3_iswcntrl_l },
  { "iswctype", (void *)iswctype },
  { "iswdigit_l", (void *)bh3_iswdigit_l },
  { "iswlower_l", (void *)bh3_iswlower_l },
  { "iswprint_l", (void *)bh3_iswprint_l },
  { "iswpunct_l", (void *)bh3_iswpunct_l },
  { "iswspace_l", (void *)bh3_iswspace_l },
  { "iswupper_l", (void *)bh3_iswupper_l },
  { "iswxdigit_l", (void *)bh3_iswxdigit_l },
  { "wctype", (void *)wctype },
  { "tolower_l", (void *)bh3_tolower_l },
  { "toupper_l", (void *)bh3_toupper_l },
  { "towlower_l", (void *)bh3_towlower_l },
  { "towupper_l", (void *)bh3_towupper_l },
  { "strcoll_l", (void *)bh3_strcoll_l },
  { "strftime_l", (void *)bh3_strftime_l },
  { "strsep", (void *)strsep },
  { "strxfrm_l", (void *)bh3_strxfrm_l },
  { "wcscoll_l", (void *)bh3_wcscoll_l },
  { "wcsxfrm_l", (void *)bh3_wcsxfrm_l },
  { "logb", (void *)logb },
  { "lrand48", (void *)bh3_lrand48 },
  { "srand48", (void *)bh3_srand48 },
  { "madvise", (void *)bh3_madvise },
  { "mkstemp", (void *)mkstemp },
  { "pclose", (void *)bh3_ret_neg1 },
  { "popen", (void *)bh3_ret_null },
  { "pthread_attr_getstack", (void *)bh3_pthread_attr_getstack },
  { "pthread_attr_getstacksize", (void *)bh3_pthread_attr_getstacksize },
  { "pthread_attr_setschedparam", (void *)bh3_pthread_attr_setschedparam },
  { "pthread_attr_setschedpolicy", (void *)bh3_ret0 },
  { "pthread_getattr_np", (void *)bh3_ret_neg1 },
  { "putc", (void *)fputc },
  { "getwc", (void *)fgetwc },
  { "putwc", (void *)fputwc },
  { "ungetwc", (void *)ungetwc },
  { "remainderf", (void *)remainderf },
  { "scalbn", (void *)scalbn },
  { "sqrtf", (void *)sqrtf },
  { "setenv", (void *)bh3_setenv },
  { "sigsuspend", (void *)bh3_ret_neg1 },
  { "stdin", (void *)&bh3_bionic_stdin },
  { "stdout", (void *)&bh3_bionic_stdout },
  { "stderr", (void *)&bh3_bionic_stderr },
  { "vsprintf", (void *)vsprintf },
  { "zError", (void *)zError },
  /* Android sensors / looper / window / asset */
  { "ALooper_forThread", (void *)bh3_ALooper_forThread },
  { "ANativeWindow_fromSurface", (void *)bh3_ANativeWindow_fromSurface },
  { "AAsset_getLength64", (void *)bh3_AAsset_getLength64 },
  { "ASensorManager_getInstance", (void *)bh3_sensor_mgr },
  { "ASensorManager_getSensorList", (void *)bh3_ret0 },
  { "ASensorManager_getDefaultSensor", (void *)bh3_ret_null },
  { "ASensorManager_createEventQueue", (void *)bh3_ret_null },
  { "ASensorManager_destroyEventQueue", (void *)bh3_ret0 },
  { "ASensorEventQueue_enableSensor", (void *)bh3_ret0 },
  { "ASensorEventQueue_disableSensor", (void *)bh3_ret0 },
  { "ASensorEventQueue_setEventRate", (void *)bh3_ret0 },
  { "ASensorEventQueue_getEvents", (void *)bh3_ret0 },
  { "ASensorEventQueue_hasEvents", (void *)bh3_ret0 },
  { "ASensor_getName", (void *)bh3_sensor_name },
  { "ASensor_getVendor", (void *)bh3_sensor_vendor },
  { "ASensor_getType", (void *)bh3_ret1 },
  { "ASensor_getResolution", (void *)bh3_sensor_res },
  { "ASensor_getMinDelay", (void *)bh3_sensor_min_delay },
  /* Python 3.11 / OpenSSL / SQLite3 / math / socket additions */
  { "__sched_cpualloc", (void *)bh3_ret_null },
  { "__sched_cpufree", (void *)bh3_ret0 },
  { "accept4", (void *)bh3_accept4 },
  { "cbrt", (void *)cbrt },
  { "copysign", (void *)copysign },
  { "dup3", (void *)bh3_dup3 },
  { "eventfd_read", (void *)bh3_eventfd_read },
  { "eventfd_write", (void *)bh3_eventfd_write },
  { "fabs", (void *)fabs },
  { "fgetxattr", (void *)bh3_ret_enosys },
  { "flistxattr", (void *)bh3_ret_enosys },
  { "forkpty", (void *)bh3_ret_enosys },
  { "fremovexattr", (void *)bh3_ret_enosys },
  { "fsetxattr", (void *)bh3_ret_enosys },
  { "gethostbyaddr_r", (void *)bh3_ret_neg1 },
  { "getpwnam_r", (void *)bh3_ret_neg1 },
  { "getxattr", (void *)bh3_ret_enosys },
  { "if_freenameindex", (void *)bh3_if_freenameindex },
  { "if_nameindex", (void *)bh3_if_nameindex },
  { "lgetxattr", (void *)bh3_ret_enosys },
  { "listxattr", (void *)bh3_ret_enosys },
  { "llistxattr", (void *)bh3_ret_enosys },
  { "lockf", (void *)bh3_lockf },
  { "log2", (void *)log2 },
  { "login_tty", (void *)bh3_ret_enosys },
  { "lremovexattr", (void *)bh3_ret_enosys },
  { "lsetxattr", (void *)bh3_ret_enosys },
  { "memfd_create", (void *)bh3_ret_enosys },
  { "mkfifoat", (void *)bh3_ret_enosys },
  { "mknod", (void *)bh3_ret_enosys },
  { "mknodat", (void *)bh3_ret_enosys },
  { "mlock", (void *)bh3_ret0 },
  { "nextafter", (void *)nextafter },
  { "openpty", (void *)bh3_ret_enosys },
  { "pipe2", (void *)bh3_pipe2 },
  { "preadv", (void *)bh3_preadv },
  { "pthread_getcpuclockid", (void *)bh3_ret_enosys },
  { "pwritev", (void *)bh3_pwritev },
  { "recvmmsg", (void *)bh3_ret_enosys },
  { "removexattr", (void *)bh3_ret_enosys },
  { "sendmmsg", (void *)bh3_ret_enosys },
  { "sethostname", (void *)bh3_ret_enosys },
  { "setxattr", (void *)bh3_ret_enosys },
  { "sigtimedwait", (void *)bh3_ret_enosys },
  { "sigwaitinfo", (void *)bh3_ret_enosys },
  { "splice", (void *)bh3_ret_enosys },
  { "atoll", (void *)atoll },
  { "llabs", (void *)llabs },
  { "memmem", (void *)bh3_memmem },
  { "srandom", (void *)bh3_srandom },
  { "strsignal", (void *)bh3_strsignal },
  { "trunc", (void *)trunc },
  { "ttyname_r", (void *)bh3_ret_neg1 },
  { "utimes", (void *)bh3_utimes },
  { "vfork", (void *)bh3_ret_enosys },
  { NULL, NULL }
};

void *bh3_extra_import_resolve(const char *name) {
  if (!name || !name[0]) return NULL;
  for (size_t i = 0; kBh3ExtraImports[i].name; i++) {
    if (kBh3ExtraImports[i].name[0] == name[0] && strcmp(kBh3ExtraImports[i].name, name) == 0)
      return kBh3ExtraImports[i].addr;
  }
  return NULL;
}
