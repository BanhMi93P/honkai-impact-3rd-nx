/* libc_shim.c -- Android Bionic TLS & ABI shims + SD path virtualization
 * for Hyper-Front-nx (UE4.25 + libc++_shared.so on Horizon OS / libnx).
 * Bionic ABI patterns adapted from BanhMi93P/megabonk-nx. */
#include "libc_shim.h"
#include "android_ndk_shim.h"
#include "apkfs.h"
#include "bh3_vloop.h"
#include "hf_config.h"
#include "hf_log.h"
#include "hf_root.h"
#include "nx_clocks.h"
#include "so_util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>

/* =========================================================================
 * Bionic TLS (tpidr_el0) & Stack Guard
 * ========================================================================= */
uint64_t hf_stack_chk_guard = 0ULL; /* matches zeroed tpidr_el0+0x28 */

void hf_install_bionic_tls(void *tls_buf) {
  if (!tls_buf) return;
  memset(tls_buf, 0, HF_BIONIC_TLS_SIZE);
  uintptr_t *slots = (uintptr_t *)tls_buf;
  slots[0] = (uintptr_t)tls_buf; /* TLS_SLOT_SELF */
  slots[5] = 0;                  /* TLS_SLOT_STACK_GUARD (+0x28) */
  __asm__ volatile("msr tpidr_el0, %0" :: "r"(tls_buf) : "memory");
}

/* =========================================================================
 * Bionic Fake __sF (stdin/stdout/stderr)
 * ========================================================================= */
uint8_t hf_bionic_sF[3][0x100];

static inline int is_fake_file(const void *f) {
  const uint8_t *p = (const uint8_t *)f;
  const uint8_t *base = &hf_bionic_sF[0][0];
  return p >= base && p < base + sizeof(hf_bionic_sF);
}

/* =========================================================================
 * Android -> Switch SD Path Virtualization
 * ========================================================================= */
static const char *const kAndroidPrefixes[] = {
    "/data/app/com.miHoYo.bh3global/lib/arm64/",
    "/sdcard/Android/data/com.miHoYo.bh3global/files/",
    "/storage/emulated/0/Android/data/com.miHoYo.bh3global/files/",
    "/data/user/0/com.miHoYo.bh3global/files/",
    "/data/data/com.miHoYo.bh3global/files/",
    "/data/user/0/com.miHoYo.bh3global/",
    "/data/data/com.miHoYo.bh3global/",
    "/data/data//files/",
    "/data/user/0//files/",
    "/data/data/",
    "/sdcard/Android/obb/com.miHoYo.bh3global/",
    "/storage/emulated/0/Android/obb/com.miHoYo.bh3global/",
};

int hf_translate_path(const char *android_path, char *out, size_t cap) {
  if (!android_path || !out || cap == 0)
    return -1;
  if (strcmp(android_path, "/__nx_config_txt__") == 0) {
    return hf_root_path(out, cap, "config.txt");
  }

  /* Map any .../lib/arm64/<so> -> <root>/lib/<so> */
  const char *lib64 = strstr(android_path, "/lib/arm64/");
  if (lib64) {
    char sub[640];
    snprintf(sub, sizeof(sub), "lib/%s", lib64 + 11);
    int rc = hf_root_path(out, cap, sub);
    for (char *q = out; *q; q++) if (*q == '\\') *q = '/';
    return rc;
  }

  int rc = 0;
  int matched = 0;
  for (size_t i = 0; i < sizeof(kAndroidPrefixes) / sizeof(kAndroidPrefixes[0]); i++) {
    size_t plen = strlen(kAndroidPrefixes[i]);
    if (strncmp(android_path, kAndroidPrefixes[i], plen) == 0) {
      const char *rel = android_path + plen;
      char sub[640];
      if (strstr(kAndroidPrefixes[i], "/obb/"))
        snprintf(sub, sizeof(sub), "obb/%s", rel);
      else if (strstr(kAndroidPrefixes[i], "/lib/arm64/"))
        snprintf(sub, sizeof(sub), "lib/%s", rel);
      else
        snprintf(sub, sizeof(sub), "files/%s", rel);
      rc = hf_root_path(out, cap, sub);
      matched = 1;
      break;
    }
  }

  if (!matched) {
    if (strncmp(android_path, "/switch/", 8) == 0)
      snprintf(out, cap, "sdmc:%s", android_path);
    else
      snprintf(out, cap, "%s", android_path);
  }

  for (char *q = out; *q; q++) {
    if (*q == '\\') *q = '/';
  }
  return rc;
}

/* =========================================================================
 * Bionic Open Flags Translation
 * ========================================================================= */
#define BIONIC_O_RDONLY    0x0000
#define BIONIC_O_WRONLY    0x0001
#define BIONIC_O_RDWR      0x0002
#define BIONIC_O_ACCMODE   0x0003
#define BIONIC_O_CREAT     0x0040
#define BIONIC_O_EXCL      0x0080
#define BIONIC_O_TRUNC     0x0200
#define BIONIC_O_APPEND    0x0400
#define BIONIC_O_NONBLOCK  0x0800
#define BIONIC_O_DIRECTORY 0x4000
#define BIONIC_O_CLOEXEC   0x80000

static int translate_open_flags(int bf) {
  int nf = 0;
  int acc = bf & BIONIC_O_ACCMODE;
  if (acc == BIONIC_O_WRONLY) nf |= O_WRONLY;
  else if (acc == BIONIC_O_RDWR) nf |= O_RDWR;
  else nf |= O_RDONLY;

  if (bf & BIONIC_O_CREAT)  nf |= O_CREAT;
  if (bf & BIONIC_O_EXCL)   nf |= O_EXCL;
  if (bf & BIONIC_O_TRUNC)  nf |= O_TRUNC;
  if (bf & BIONIC_O_APPEND) nf |= O_APPEND;
#ifdef O_NONBLOCK
  if (bf & BIONIC_O_NONBLOCK) nf |= O_NONBLOCK;
#endif
#ifdef O_DIRECTORY
  if (bf & BIONIC_O_DIRECTORY) nf |= O_DIRECTORY;
#endif
  return nf;
}

/* =========================================================================
 * Bionic stat / dirent
 * ========================================================================= */
static uint64_t bh3_fnv1a64(const char *s) {
  uint64_t h = 14695981039346656037ULL;
  if (s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      h ^= (uint64_t)(*p);
      h *= 1099511628211ULL;
    }
  }
  return h ? h : 1ULL;
}
static uint64_t g_bh3_fd_ino[1024];

static void convert_stat(const struct stat *in, struct hf_bionic_stat *out) {
  memset(out, 0, sizeof(*out));
  out->st_dev          = (uint64_t)in->st_dev;
  out->st_ino          = (uint64_t)in->st_ino;
  out->st_mode         = (uint32_t)in->st_mode;
  out->st_nlink        = (uint32_t)in->st_nlink;
  out->st_uid          = (uint32_t)in->st_uid;
  out->st_gid          = (uint32_t)in->st_gid;
  out->st_rdev         = (uint64_t)in->st_rdev;
  out->st_size         = (int64_t)in->st_size;
  out->st_blksize      = (int32_t)in->st_blksize;
  out->st_blocks       = (int64_t)in->st_blocks;
  out->st_atim.tv_sec  = (int64_t)in->st_atime;
  out->st_mtim.tv_sec  = (int64_t)in->st_mtime;
  out->st_ctim.tv_sec  = (int64_t)in->st_ctime;
}

#define BIONIC_ETIMEDOUT 110

volatile int g_hf_py_trace = 0;
/* Keep libnx __nx_dev_path_buf past tp+0x200 so long SD paths never overwrite
 * nn::os::ThreadType::name_pointer (tp+0x1A8) and crash Ryujinx's KThread.GetThreadName(). */
__attribute__((used)) _Thread_local uint64_t hf_ryujinx_tls_guard[64];
static int g_py_trace_left = 250;
static int g_zuzong_log_fd = -1;
static int g_mf_log_fd = -1;

static void *g_wait_seen[24];
static int g_wait_seen_cnt = 0;

typedef struct {
  volatile uintptr_t tid;
  const char *op;
  void *obj;
  void *ra;
  uint64_t count;
  uint64_t last_ms;
  volatile int blocked;
} HfThrWaitSlot;

static HfThrWaitSlot g_thr_waits[32];
static volatile uintptr_t g_game_tid = 0;
static volatile uintptr_t g_ue4_base_addr = 0;
static volatile int g_lock_stall_log_cnt = 0;

static inline uint64_t thr_now_ms(void) {
  return armTicksToNs(armGetSystemTick()) / 1000000ULL;
}

static inline uintptr_t thr_ue4_off(void *ra) {
  uintptr_t a = (uintptr_t)ra;
  uintptr_t b = g_ue4_base_addr;
  if (b && a >= b && a < b + 0x10000000u) return a - b;
  return 0;
}

void hf_set_game_thread_info(uintptr_t tid, uintptr_t ue4_base) {
  g_game_tid = tid;
  g_ue4_base_addr = ue4_base;
  hf_log_printf("[thr-wait] Tracked GAME tid=0x%lx ue4_base=0x%lx\n",
                (unsigned long)tid, (unsigned long)ue4_base);
}

static HfThrWaitSlot *thr_wait_slot(void) {
  uintptr_t tid = (uintptr_t)pthread_self();
  if (!tid) return NULL;
  for (int i = 0; i < 32; i++) {
    if (g_thr_waits[i].tid == tid) return &g_thr_waits[i];
  }
  for (int i = 0; i < 32; i++) {
    if (g_thr_waits[i].tid == 0 &&
        __sync_bool_compare_and_swap(&g_thr_waits[i].tid, 0, tid)) {
      return &g_thr_waits[i];
    }
  }
  return NULL;
}

static inline void thr_wait_enter(HfThrWaitSlot *s, const char *op, void *obj, void *ra) {
  if (!s) return;
  s->op = op;
  s->obj = obj;
  s->ra = ra;
  s->last_ms = thr_now_ms();
  s->count++;
  __atomic_store_n(&s->blocked, 1, __ATOMIC_RELEASE);
}

static inline void thr_wait_leave(HfThrWaitSlot *s) {
  if (!s) return;
  __atomic_store_n(&s->blocked, 0, __ATOMIC_RELEASE);
}

void hf_dump_thread_waits(void) {
  uint64_t now = thr_now_ms();
  uintptr_t gtid = g_game_tid;
  hf_log_printf("[thr-wait] === Thread Wait Dump (now=%llums game_tid=0x%lx) ===\n",
                (unsigned long long)now, (unsigned long)gtid);
  for (int i = 0; i < 32; i++) {
    uintptr_t tid = g_thr_waits[i].tid;
    if (!tid) continue;
    const char *tag = (tid == gtid) ? "[GAME]" : "[work]";
    void *ra = g_thr_waits[i].ra;
    HfSoModule *mod = hf_so_find_by_addr(ra);
    const char *mname = mod ? mod->name : "NRO";
    unsigned long off = mod ? (unsigned long)((uintptr_t)ra - mod->load_virtbase)
                            : (unsigned long)thr_ue4_off(ra);
    hf_log_printf("[thr-wait] %s tid=0x%lx op=%s obj=%p ra=%p (%s+0x%lx) blocked=%d cnt=%llu last=%llums (age=%lldms)\n",
                  tag, (unsigned long)tid,
                  g_thr_waits[i].op ? g_thr_waits[i].op : "?",
                  g_thr_waits[i].obj, ra, mname, off,
                  g_thr_waits[i].blocked,
                  (unsigned long long)g_thr_waits[i].count,
                  (unsigned long long)g_thr_waits[i].last_ms,
                  (long long)(now - g_thr_waits[i].last_ms));
  }
}

void hf_py_trace_rearm(int budget) {
  g_hf_py_trace = 1;
  g_py_trace_left = budget;
  g_wait_seen_cnt = 0;
  g_lock_stall_log_cnt = 0;
}

static void py_wait_probe(const char *tag, void *ra, long ms_or_us) {
  if (!g_hf_py_trace) return;
  for (int i = 0; i < g_wait_seen_cnt; i++) {
    if (g_wait_seen[i] == ra) return;
  }
  if (g_wait_seen_cnt < 24) {
    g_wait_seen[g_wait_seen_cnt++] = ra;
    hf_log_printf("[wait] %s(%ld) ra=%p\n", tag, ms_or_us, ra);
  }
}

int hf_usleep(unsigned int usec) {
  void *ra = __builtin_return_address(0);
  py_wait_probe("usleep", ra, (long)usec);
  HfThrWaitSlot *s = g_hf_cfg.debug ? thr_wait_slot() : NULL;
  thr_wait_enter(s, "usleep", (void *)(uintptr_t)usec, ra);
  HfGcParkFrame pf;
  HF_GC_PARK_ENTER(pf);
  int r = usleep(usec);
  HF_GC_PARK_EXIT(pf);
  thr_wait_leave(s);
  return r;
}

int hf_nanosleep(const struct timespec *req, struct timespec *rem) {
  void *ra = __builtin_return_address(0);
  long ms = req ? (long)(req->tv_sec * 1000L + req->tv_nsec / 1000000L) : -1L;
  py_wait_probe("nanosleep", ra, ms);
  HfThrWaitSlot *s = g_hf_cfg.debug ? thr_wait_slot() : NULL;
  thr_wait_enter(s, "nanosleep", (void *)(uintptr_t)ms, ra);
  HfGcParkFrame pf;
  HF_GC_PARK_ENTER(pf);
  int r = nanosleep(req, rem);
  HF_GC_PARK_EXIT(pf);
  thr_wait_leave(s);
  return r;
}

static void io_ring_push(const char *fmt, ...);
static int fakefd_open_special(const char *p);
static int fakefd_fstat_special(int fd, struct hf_bionic_stat *st);

/* ---- Negative + Positive stat/access caches (FNV-1a + djb2 CI, 8-way probe) ---- */
#define HF_NEG_STAT_SLOTS 4096u
#define HF_POS_STAT_SLOTS 8192u
#define HF_POS_STAT_PROBE 8u
typedef struct {
  uint64_t h1;
  uint64_t h2;
  uint32_t st_mode;
  int64_t  st_size;
  int64_t  st_mtime_sec;
  uint64_t st_ino;
  uint8_t  pinned;
} HfPosStatEntry;
static uint64_t       g_neg_stat_ht[HF_NEG_STAT_SLOTS];
static HfPosStatEntry g_pos_stat_ht[HF_POS_STAT_SLOTS];
static Mutex          g_neg_stat_lock;
static volatile int   g_stat_prewarmed = 0;

static uint64_t neg_stat_hash(const char *s) {
  uint64_t h = 14695981039346656037ULL;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    h ^= (uint64_t)*p;
    h *= 1099511628211ULL;
  }
  return h ? h : 1ULL;
}
static uint64_t neg_stat_hash2(const char *s) {
  uint64_t h = 5381ULL;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    h = ((h << 5) + h) ^ (uint64_t)*p;
  }
  return h ? h : 1ULL;
}
static uint64_t stat_path_h1_ci(const char *s) {
  uint64_t h = 14695981039346656037ULL;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
    h ^= (uint64_t)c;
    h *= 1099511628211ULL;
  }
  return h ? h : 1ULL;
}
static uint64_t stat_path_h2_ci(const char *s) {
  uint64_t h = 5381ULL;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
    h = ((h << 5) + h) ^ (uint64_t)c;
  }
  return h ? h : 1ULL;
}
static int neg_stat_lookup(const char *m) {
  uint64_t h = stat_path_h1_ci(m);
  mutexLock(&g_neg_stat_lock);
  int hit = (g_neg_stat_ht[h & (HF_NEG_STAT_SLOTS - 1u)] == h);
  mutexUnlock(&g_neg_stat_lock);
  return hit;
}
static void neg_stat_insert(const char *m) {
  uint64_t h = stat_path_h1_ci(m);
  mutexLock(&g_neg_stat_lock);
  g_neg_stat_ht[h & (HF_NEG_STAT_SLOTS - 1u)] = h;
  mutexUnlock(&g_neg_stat_lock);
}
static int pos_stat_lookup(const char *m, struct hf_bionic_stat *out_st) {
  uint64_t h1 = stat_path_h1_ci(m);
  uint64_t h2 = stat_path_h2_ci(m);
  uint32_t base = (uint32_t)(h1 & (HF_POS_STAT_SLOTS - 1u));
  int hit = 0;
  mutexLock(&g_neg_stat_lock);
  for (uint32_t p = 0; p < HF_POS_STAT_PROBE; p++) {
    HfPosStatEntry *e = &g_pos_stat_ht[(base + p) & (HF_POS_STAT_SLOTS - 1u)];
    if (e->h1 == h1 && e->h2 == h2) {
      hit = 1;
      if (out_st) {
        memset(out_st, 0, sizeof(*out_st));
        out_st->st_dev = 1;
        out_st->st_ino = e->st_ino ? e->st_ino : h1;
        out_st->st_mode = e->st_mode;
        out_st->st_nlink = S_ISDIR(e->st_mode) ? 2 : 1;
        out_st->st_size = e->st_size;
        out_st->st_blksize = 4096;
        out_st->st_blocks = (e->st_size + 511LL) / 512LL;
        out_st->st_mtim.tv_sec = e->st_mtime_sec;
        out_st->st_atim.tv_sec = e->st_mtime_sec;
        out_st->st_ctim.tv_sec = e->st_mtime_sec;
      }
      break;
    }
  }
  mutexUnlock(&g_neg_stat_lock);
  return hit;
}
static void pos_stat_insert_ex_locked(const char *m, uint32_t st_mode, int64_t st_size,
                                      int64_t st_mtime_sec, uint64_t ino, uint8_t pinned) {
  uint64_t h1 = stat_path_h1_ci(m);
  uint64_t h2 = stat_path_h2_ci(m);
  uint32_t base = (uint32_t)(h1 & (HF_POS_STAT_SLOTS - 1u));
  HfPosStatEntry *victim = NULL;
  for (uint32_t p = 0; p < HF_POS_STAT_PROBE; p++) {
    HfPosStatEntry *e = &g_pos_stat_ht[(base + p) & (HF_POS_STAT_SLOTS - 1u)];
    if (e->h1 == h1 && e->h2 == h2) { victim = e; break; }
    if (e->h1 == 0) { victim = e; break; }
    if (!victim && !e->pinned) victim = e;
  }
  if (!victim) {
    if (!pinned) return;
    victim = &g_pos_stat_ht[base];
  }
  victim->h1 = h1;
  victim->h2 = h2;
  victim->st_mode = st_mode;
  victim->st_size = st_size;
  victim->st_mtime_sec = st_mtime_sec;
  victim->st_ino = ino ? ino : h1;
  victim->pinned = pinned;
}
static void pos_stat_insert(const char *m, const struct stat *nst, uint64_t ino) {
  if (!m || !nst) return;
  mutexLock(&g_neg_stat_lock);
  pos_stat_insert_ex_locked(m, (uint32_t)nst->st_mode, (int64_t)nst->st_size,
                            (int64_t)nst->st_mtime, ino, 0);
  mutexUnlock(&g_neg_stat_lock);
}
static void __attribute__((unused)) pos_stat_evict_path(const char *m) {
  if (!m || !m[0]) return;
  uint64_t h1 = stat_path_h1_ci(m);
  uint64_t h2 = stat_path_h2_ci(m);
  uint32_t base = (uint32_t)(h1 & (HF_POS_STAT_SLOTS - 1u));
  mutexLock(&g_neg_stat_lock);
  for (uint32_t p = 0; p < HF_POS_STAT_PROBE; p++) {
    HfPosStatEntry *e = &g_pos_stat_ht[(base + p) & (HF_POS_STAT_SLOTS - 1u)];
    if (e->h1 == h1 && e->h2 == h2 && !e->pinned) {
      e->h1 = 0;
      e->h2 = 0;
      break;
    }
  }
  mutexUnlock(&g_neg_stat_lock);
}
static void neg_stat_invalidate_all(void) {
  mutexLock(&g_neg_stat_lock);
  memset(g_neg_stat_ht, 0, sizeof(g_neg_stat_ht));
  for (uint32_t i = 0; i < HF_POS_STAT_SLOTS; i++) {
    if (!g_pos_stat_ht[i].pinned) {
      g_pos_stat_ht[i].h1 = 0;
      g_pos_stat_ht[i].h2 = 0;
    }
  }
  mutexUnlock(&g_neg_stat_lock);
}

static void bh3_prewarm_stat_cache_once(void) {
  if (__atomic_load_n(&g_stat_prewarmed, __ATOMIC_ACQUIRE)) return;
  mutexLock(&g_neg_stat_lock);
  if (g_stat_prewarmed) {
    mutexUnlock(&g_neg_stat_lock);
    return;
  }
  g_stat_prewarmed = 1;
  mutexUnlock(&g_neg_stat_lock);

  const char *root = hf_root_dir();
  if (!root || !root[0]) return;
  FsFileSystem *sdmc = fsdevGetDeviceFileSystem("sdmc");
  if (!sdmc) return;

  FsDirectoryEntry *ents = (FsDirectoryEntry *)malloc(64u * sizeof(FsDirectoryEntry));
  if (!ents) return;

  static const char *const kPrewarmDirs[] = {
    "files/StreamingAsb/android",
    "files/StreamingAsb",
    "files/Data/data",
    "files/Data",
    "files/Asb/android",
    "files/assets/Audio/GeneratedSoundBanks/Android",
    "files/assets/Audio/GeneratedSoundBanks/Android/Japanese",
    "files/assets/Audio/GeneratedSoundBanks/Android/Chinese",
    "files/assets/Audio/GeneratedSoundBanks/Android/English",
    "files/assets/Video",
    "resources",
    "resources/assets",
  };
  u64 t0 = armGetSystemTick();
  int total_ents = 0;
  int total_dirs = 0;
  char sample_name[96] = "(none)";
  int sample_type = -1;
  long long sample_size = -1;

  for (size_t di = 0; di < sizeof(kPrewarmDirs) / sizeof(kPrewarmDirs[0]); di++) {
    if (total_ents >= 2500) break;
    char dir_full[512];
    hf_root_path(dir_full, sizeof(dir_full), kPrewarmDirs[di]);
    for (char *q = dir_full; *q; q++) if (*q == '\\') *q = '/';
    size_t dlen = strlen(dir_full);
    while (dlen > 1 && dir_full[dlen - 1] == '/') dir_full[--dlen] = '\0';

    const char *fs_path = dir_full;
    if (strncmp(fs_path, "sdmc:", 5) == 0) fs_path += 5;
    if (fs_path[0] == '\0') continue;

    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(sdmc, fs_path,
                                   FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir))) {
      continue;
    }
    int dir_cnt = 0;
    mutexLock(&g_neg_stat_lock);
    for (;;) {
      if (total_ents + dir_cnt >= 2500) break;
      s64 got = 0;
      if (R_FAILED(fsDirRead(&dir, &got, 64, ents)) || got <= 0) break;
      for (s64 ei = 0; ei < got; ei++) {
        if (total_ents + dir_cnt >= 2500) break;
        if (!ents[ei].name[0]) continue;
        if (ents[ei].type == FsDirEntryType_File && ents[ei].file_size <= 0) continue;
        char full[640];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_full, ents[ei].name);
        if (n <= 0 || n >= (int)sizeof(full)) continue;
        uint32_t mode = (ents[ei].type == FsDirEntryType_Dir) ? (S_IFDIR | 0777) : (S_IFREG | 0666);
        pos_stat_insert_ex_locked(full, mode, (int64_t)ents[ei].file_size, 1700000000LL,
                                  bh3_fnv1a64(full), 1);
        if (sample_type < 0 && ents[ei].type == FsDirEntryType_File) {
          snprintf(sample_name, sizeof(sample_name), "%s", ents[ei].name);
          sample_type = (int)ents[ei].type;
          sample_size = (long long)ents[ei].file_size;
        }
        dir_cnt++;
      }
    }
    mutexUnlock(&g_neg_stat_lock);
    fsDirClose(&dir);
    total_ents += dir_cnt;
    total_dirs++;
  }
  free(ents);
  unsigned long long ms = (unsigned long long)(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL);
  hf_log_printf("[io/STAT-PREWARM] cached %d entries across %d dirs in %llu ms (sample='%s' t=%d sz=%lld)\n",
                total_ents, total_dirs, ms, sample_name, sample_type, sample_size);
}

/* ---- 256-slot x 64 KB (16 MB lazy heap) path-hash-keyed LRU cache ---- */
#define HF_PCACHE_SLOTS     256
#define HF_PCACHE_BLKSZ     65536u
#define HF_PCACHE_MAX_READ  262144u
#define HF_MAX_RO_FILES     192
#define HF_VFD_BASE         0x80000
#define HF_VFD_MAX_OPEN     512
#define HF_VFD_POOL_SZ      512
#define HF_VFD_MAX_OS_FDS   96
static uint64_t g_io_ticks     = 0;
static uint64_t g_io_sd_bytes  = 0;
static uint64_t g_io_pc_hits   = 0;
static uint64_t g_io_pc_misses = 0;
static uint64_t g_io_opens     = 0;
static uint64_t g_io_stats     = 0;
static uint64_t g_io_ro_attach = 0;
static uint64_t g_io_ro_bypass = 0;

void hf_io_get_perf_counters(HfIoPerfCounters *out) {
  if (!out) return;
  out->io_ticks  = __atomic_load_n(&g_io_ticks, __ATOMIC_RELAXED);
  out->sd_bytes  = __atomic_load_n(&g_io_sd_bytes, __ATOMIC_RELAXED);
  out->pc_hits   = __atomic_load_n(&g_io_pc_hits, __ATOMIC_RELAXED);
  out->pc_misses = __atomic_load_n(&g_io_pc_misses, __ATOMIC_RELAXED);
  out->opens     = __atomic_load_n(&g_io_opens, __ATOMIC_RELAXED);
  out->stats     = __atomic_load_n(&g_io_stats, __ATOMIC_RELAXED);
  out->ro_attach = __atomic_load_n(&g_io_ro_attach, __ATOMIC_RELAXED);
  out->ro_bypass = __atomic_load_n(&g_io_ro_bypass, __ATOMIC_RELAXED);
}
typedef struct {
  uint64_t path_hash;
  int64_t  block_off;
  ssize_t  valid_len;
  uint64_t stamp;
} HfPreadSlot;
typedef struct {
  int      os_fd;
  uint64_t h1;
  uint64_t h2;
  int64_t  size;
  uint64_t stamp;
  uint64_t fd_stamp;
  int      refcnt;
  uint8_t  valid;
  char     path[512];
} HfVfdPoolSlot;
typedef struct {
  int     used;
  int     pool_idx;
  int64_t pos;
} HfVfdHandle;
typedef struct {
  FILE    *fp;
  int      fd;
  int64_t  pos;
  int64_t  size;
  int      eof;
  int      err;
} HfRoFile;
static HfPreadSlot   g_pcache[HF_PCACHE_SLOTS];
static HfVfdPoolSlot g_vfd_pool[HF_VFD_POOL_SZ];
static int           g_vfd_pool_inited = 0;
static HfVfdHandle   g_vfd_handles[HF_VFD_MAX_OPEN];
static uint64_t      g_vfd_stamp = 1;
static uint64_t      g_vfd_fd_stamp = 1;
static int           g_vfd_live_os_fds = 0;
static HfRoFile      g_ro_files[HF_MAX_RO_FILES];
static uint8_t      *g_pcache_slab = NULL;
static int           g_pcache_slab_tried = 0;
static uint64_t      g_pcache_stamp = 1;
static Mutex         g_pread_lock;
static uint8_t       g_ro_fd[1024];
static int64_t       g_ro_pos[1024];

static ssize_t pcache_read_locked(int fd, uint64_t path_hash, void *buf, size_t n, int64_t off,
                                  int is_ro_tracked, int *out_err);

static inline int hf_is_vfd(int fd) {
  return fd >= HF_VFD_BASE && fd < HF_VFD_BASE + HF_VFD_MAX_OPEN;
}

static void vfd_pool_init_locked(void) {
  if (!g_vfd_pool_inited) {
    g_vfd_pool_inited = 1;
    for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
      g_vfd_pool[i].os_fd = -1;
      g_vfd_pool[i].refcnt = 0;
    }
  }
}

static int ends_with_ci(const char *s, size_t len, const char *sfx) {
  size_t sl = strlen(sfx);
  if (len < sl) return 0;
  const char *p = s + (len - sl);
  for (size_t i = 0; i < sl; i++) {
    unsigned char a = (unsigned char)p[i];
    unsigned char b = (unsigned char)sfx[i];
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    if (a != b) return 0;
  }
  return 1;
}

static int bh3_wfd_find_by_path(const char *path);

static int is_poolable_asset_path(const char *m) {
  if (!m || !m[0]) return 0;
  size_t len = strlen(m);
  if (!(ends_with_ci(m, len, ".wmv") || ends_with_ci(m, len, ".unity3d") ||
        ends_with_ci(m, len, ".pck") || ends_with_ci(m, len, ".usm") ||
        ends_with_ci(m, len, ".dat") || ends_with_ci(m, len, ".imy") ||
        ends_with_ci(m, len, ".bytes") || ends_with_ci(m, len, ".asb") ||
        ends_with_ci(m, len, ".resS") || ends_with_ci(m, len, ".resource") ||
        ends_with_ci(m, len, ".assets") || ends_with_ci(m, len, ".acb") ||
        ends_with_ci(m, len, ".awb") || ends_with_ci(m, len, ".wem") ||
        ends_with_ci(m, len, ".bnk"))) {
    return 0;
  }
  return (bh3_wfd_find_by_path(m) < 0);
}

static void vfd_evict_one_os_fd_locked(int skip_idx) {
  int victim = -1;
  uint64_t best = UINT64_MAX;
  for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
    if (i == skip_idx || g_vfd_pool[i].os_fd < 0) continue;
    if (g_vfd_pool[i].refcnt == 0 && g_vfd_pool[i].fd_stamp < best) {
      best = g_vfd_pool[i].fd_stamp;
      victim = i;
    }
  }
  if (victim < 0) {
    best = UINT64_MAX;
    for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
      if (i == skip_idx || g_vfd_pool[i].os_fd < 0) continue;
      if (g_vfd_pool[i].fd_stamp < best) {
        best = g_vfd_pool[i].fd_stamp;
        victim = i;
      }
    }
  }
  if (victim >= 0) {
    close(g_vfd_pool[victim].os_fd);
    g_vfd_pool[victim].os_fd = -1;
    g_vfd_pool[victim].fd_stamp = 0;
    if (g_vfd_live_os_fds > 0) g_vfd_live_os_fds--;
  }
}

static int vfd_ensure_os_fd_locked(int pidx) {
  if (pidx < 0 || pidx >= HF_VFD_POOL_SZ) return -1;
  HfVfdPoolSlot *sl = &g_vfd_pool[pidx];
  if (!sl->valid) return -1;
  if (sl->os_fd >= 0) {
    sl->fd_stamp = g_vfd_fd_stamp++;
    return sl->os_fd;
  }
  char pcopy[512];
  uint64_t h1 = sl->h1;
  uint64_t h2 = sl->h2;
  snprintf(pcopy, sizeof(pcopy), "%s", sl->path);
  mutexUnlock(&g_pread_lock);

  u64 op_t0 = armGetSystemTick();
  int rfd = open(pcopy, O_RDONLY);
  __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - op_t0, __ATOMIC_RELAXED);
  __atomic_add_fetch(&g_io_opens, 1, __ATOMIC_RELAXED);

  mutexLock(&g_pread_lock);
  sl = &g_vfd_pool[pidx];
  if (!sl->valid || sl->h1 != h1 || sl->h2 != h2) {
    if (rfd >= 0) close(rfd);
    return -1;
  }
  if (sl->os_fd >= 0) {
    if (rfd >= 0) close(rfd);
    sl->fd_stamp = g_vfd_fd_stamp++;
    return sl->os_fd;
  }
  if (rfd < 0) return -1;
  if (g_vfd_live_os_fds >= HF_VFD_MAX_OS_FDS) {
    vfd_evict_one_os_fd_locked(pidx);
  }
  sl->os_fd = rfd;
  sl->fd_stamp = g_vfd_fd_stamp++;
  g_vfd_live_os_fds++;
  return rfd;
}

static void vfd_evict_path_locked(uint64_t h1, uint64_t h2) {
  vfd_pool_init_locked();
  for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
    if (g_vfd_pool[i].valid && g_vfd_pool[i].h1 == h1 && g_vfd_pool[i].h2 == h2 &&
        g_vfd_pool[i].refcnt == 0) {
      if (g_vfd_pool[i].os_fd >= 0) {
        close(g_vfd_pool[i].os_fd);
        g_vfd_pool[i].os_fd = -1;
        if (g_vfd_live_os_fds > 0) g_vfd_live_os_fds--;
      }
      g_vfd_pool[i].valid = 0;
      g_vfd_pool[i].h1 = 0;
      g_vfd_pool[i].h2 = 0;
      g_vfd_pool[i].size = 0;
      g_vfd_pool[i].fd_stamp = 0;
      g_vfd_pool[i].path[0] = '\0';
    }
  }
}

static int vfd_open_readonly(const char *m, int *out_errno) {
  uint64_t h1 = bh3_fnv1a64(m);
  uint64_t h2 = neg_stat_hash2(m);
  mutexLock(&g_pread_lock);
  vfd_pool_init_locked();
  for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
    if (g_vfd_pool[i].valid && g_vfd_pool[i].h1 == h1 && g_vfd_pool[i].h2 == h2) {
      for (int hi = 0; hi < HF_VFD_MAX_OPEN; hi++) {
        if (!g_vfd_handles[hi].used) {
          g_vfd_pool[i].refcnt++;
          g_vfd_pool[i].stamp = g_vfd_stamp++;
          g_vfd_handles[hi].used = 1;
          g_vfd_handles[hi].pool_idx = i;
          g_vfd_handles[hi].pos = 0;
          mutexUnlock(&g_pread_lock);
          return HF_VFD_BASE + hi;
        }
      }
      mutexUnlock(&g_pread_lock);
      return -2;
    }
  }
  /* Verify handle & metadata slots are available BEFORE opening on SD */
  int can_handle = 0, can_meta = 0;
  for (int hi = 0; hi < HF_VFD_MAX_OPEN; hi++) {
    if (!g_vfd_handles[hi].used) { can_handle = 1; break; }
  }
  for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
    if (!g_vfd_pool[i].valid || g_vfd_pool[i].refcnt == 0) { can_meta = 1; break; }
  }
  mutexUnlock(&g_pread_lock);
  if (!can_handle || !can_meta) return -2;

  u64 op_t0 = armGetSystemTick();
  int rfd = open(m, O_RDONLY);
  int saved_err = errno;
  __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - op_t0, __ATOMIC_RELAXED);
  __atomic_add_fetch(&g_io_opens, 1, __ATOMIC_RELAXED);
  if (rfd < 0) {
    if (out_errno) *out_errno = saved_err;
    return -1;
  }
  int64_t fsz = 0;
  struct hf_bionic_stat pst;
  if (pos_stat_lookup(m, &pst)) {
    if (!S_ISREG(pst.st_mode)) {
      close(rfd);
      return -2;
    }
    fsz = (int64_t)pst.st_size;
  } else {
    struct stat st;
    u64 st_t0 = armGetSystemTick();
    int st_ok = (fstat(rfd, &st) == 0);
    __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - st_t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_io_stats, 1, __ATOMIC_RELAXED);
    if (!st_ok || !S_ISREG(st.st_mode)) {
      close(rfd);
      return -2;
    }
    fsz = (int64_t)st.st_size;
    pos_stat_insert(m, &st, h1);
  }

  mutexLock(&g_pread_lock);
  vfd_pool_init_locked();
  /* Check if another thread raced and populated the same entry */
  for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
    if (g_vfd_pool[i].valid && g_vfd_pool[i].h1 == h1 && g_vfd_pool[i].h2 == h2) {
      int hslot = -1;
      for (int hi = 0; hi < HF_VFD_MAX_OPEN; hi++) {
        if (!g_vfd_handles[hi].used) { hslot = hi; break; }
      }
      if (hslot >= 0) {
        g_vfd_pool[i].refcnt++;
        g_vfd_pool[i].stamp = g_vfd_stamp++;
        g_vfd_handles[hslot].used = 1;
        g_vfd_handles[hslot].pool_idx = i;
        g_vfd_handles[hslot].pos = 0;
        mutexUnlock(&g_pread_lock);
        close(rfd);
        return HF_VFD_BASE + hslot;
      }
      mutexUnlock(&g_pread_lock);
      close(rfd);
      return -2;
    }
  }
  int victim = -1;
  uint64_t best_stamp = UINT64_MAX;
  for (int i = 0; i < HF_VFD_POOL_SZ; i++) {
    if (!g_vfd_pool[i].valid) { victim = i; break; }
    if (g_vfd_pool[i].refcnt == 0 && g_vfd_pool[i].stamp < best_stamp) {
      best_stamp = g_vfd_pool[i].stamp;
      victim = i;
    }
  }
  int hslot = -1;
  for (int hi = 0; hi < HF_VFD_MAX_OPEN; hi++) {
    if (!g_vfd_handles[hi].used) { hslot = hi; break; }
  }
  if (victim >= 0 && hslot >= 0) {
    if (g_vfd_pool[victim].os_fd >= 0) {
      close(g_vfd_pool[victim].os_fd);
      g_vfd_pool[victim].os_fd = -1;
      if (g_vfd_live_os_fds > 0) g_vfd_live_os_fds--;
    }
    if (g_vfd_live_os_fds >= HF_VFD_MAX_OS_FDS) {
      vfd_evict_one_os_fd_locked(victim);
    }
    g_vfd_pool[victim].os_fd = rfd;
    g_vfd_pool[victim].h1 = h1;
    g_vfd_pool[victim].h2 = h2;
    g_vfd_pool[victim].size = fsz;
    g_vfd_pool[victim].stamp = g_vfd_stamp++;
    g_vfd_pool[victim].fd_stamp = g_vfd_fd_stamp++;
    g_vfd_pool[victim].refcnt = 1;
    g_vfd_pool[victim].valid = 1;
    snprintf(g_vfd_pool[victim].path, sizeof(g_vfd_pool[victim].path), "%s", m);
    g_vfd_live_os_fds++;
    g_vfd_handles[hslot].used = 1;
    g_vfd_handles[hslot].pool_idx = victim;
    g_vfd_handles[hslot].pos = 0;
    mutexUnlock(&g_pread_lock);
    return HF_VFD_BASE + hslot;
  }
  mutexUnlock(&g_pread_lock);
  close(rfd);
  return -2;
}

static HfRoFile *ro_file_find_locked(FILE *f) {
  if (!f) return NULL;
  for (int i = 0; i < HF_MAX_RO_FILES; i++) {
    if (g_ro_files[i].fp == f) return &g_ro_files[i];
  }
  return NULL;
}

static void ro_file_detach_locked(FILE *f, int sync_pos) {
  if (!f) return;
  for (int i = 0; i < HF_MAX_RO_FILES; i++) {
    if (g_ro_files[i].fp == f) {
      if (sync_pos && g_ro_files[i].fd >= 0 && g_ro_files[i].pos >= 0) {
        lseek(g_ro_files[i].fd, (off_t)g_ro_files[i].pos, SEEK_SET);
      }
      if (g_ro_files[i].fd >= 0 && g_ro_files[i].fd < 1024) {
        g_ro_fd[g_ro_files[i].fd] = 0;
        g_ro_pos[g_ro_files[i].fd] = -1;
      }
      g_ro_files[i].fp = NULL;
      g_ro_files[i].fd = -1;
      g_ro_files[i].pos = 0;
      g_ro_files[i].size = 0;
      g_ro_files[i].eof = 0;
      g_ro_files[i].err = 0;
      break;
    }
  }
}

static void ro_file_attach_locked(FILE *f, int fd, int64_t size) {
  if (!f || fd < 0 || fd >= 1024) return;
  ro_file_detach_locked(f, 0);
  for (int i = 0; i < HF_MAX_RO_FILES; i++) {
    if (!g_ro_files[i].fp) {
      g_ro_files[i].fp = f;
      g_ro_files[i].fd = fd;
      g_ro_files[i].pos = 0;
      g_ro_files[i].size = size;
      g_ro_files[i].eof = 0;
      g_ro_files[i].err = 0;
      g_ro_fd[fd] = 1;
      g_ro_pos[fd] = 0;
      __atomic_add_fetch(&g_io_ro_attach, 1, __ATOMIC_RELAXED);
      return;
    }
  }
  __atomic_add_fetch(&g_io_ro_bypass, 1, __ATOMIC_RELAXED);
}

static uint8_t *pcache_ensure_slab_locked(void) {
  if (!g_pcache_slab && !g_pcache_slab_tried) {
    g_pcache_slab_tried = 1;
    g_pcache_slab = (uint8_t *)malloc((size_t)HF_PCACHE_SLOTS * (size_t)HF_PCACHE_BLKSZ);
  }
  return g_pcache_slab;
}

static size_t pcache_release_slab_for_oom(void) {
  size_t freed = 0;
  mutexLock(&g_pread_lock);
  for (int i = 0; i < HF_PCACHE_SLOTS; i++) {
    g_pcache[i].valid_len = 0;
    g_pcache[i].path_hash = 0;
  }
  if (g_pcache_slab) {
    freed = (size_t)HF_PCACHE_SLOTS * (size_t)HF_PCACHE_BLKSZ;
    free(g_pcache_slab);
    g_pcache_slab = NULL;
    g_pcache_slab_tried = 1;
  }
  mutexUnlock(&g_pread_lock);
  return freed;
}

static void ro_fd_detach_locked(int fd, int sync_kernel_pos) {
  if (fd >= 0 && fd < 1024 && g_ro_fd[fd]) {
    if (sync_kernel_pos && g_ro_pos[fd] >= 0) {
      lseek(fd, (off_t)g_ro_pos[fd], SEEK_SET);
    }
    g_ro_fd[fd] = 0;
    g_ro_pos[fd] = -1;
  }
}

static void pcache_invalidate_path_locked(uint64_t ph) {
  if (!ph) return;
  for (int i = 0; i < HF_PCACHE_SLOTS; i++) {
    if (g_pcache[i].path_hash == ph && g_pcache[i].valid_len > 0)
      g_pcache[i].valid_len = 0;
  }
}

static void pcache_invalidate_fd_locked(int fd) {
  if (fd >= 0 && fd < 1024 && g_bh3_fd_ino[fd]) {
    pcache_invalidate_path_locked(g_bh3_fd_ino[fd]);
  }
}

static void pcache_invalidate_fd_tagged(int fd, const char *who) {
  if (fd < 0 || fd >= 1024) return;
  uint64_t ph = g_bh3_fd_ino[fd];
  if (!ph) return;
  int evicted = 0;
  mutexLock(&g_pread_lock);
  ro_fd_detach_locked(fd, 0);
  for (int i = 0; i < HF_PCACHE_SLOTS; i++) {
    if (g_pcache[i].path_hash == ph && g_pcache[i].valid_len > 0) {
      g_pcache[i].valid_len = 0;
      evicted++;
    }
  }
  mutexUnlock(&g_pread_lock);
  if (evicted > 0 && who) {
    static int s_pinv_log = 0;
    if (s_pinv_log++ < 16) {
      hf_log_printf("[io/PCACHE-INV] %s evicted %d stale slot(s) for fd=%d\n", who, evicted, fd);
    }
  }
}

static ssize_t read_full_locked(int fd, void *buf, size_t n) {
  uint8_t *dst = (uint8_t *)buf;
  size_t total = 0;
  while (total < n) {
    ssize_t r = read(fd, dst + total, n - total);
    if (r > 0) {
      total += (size_t)r;
    } else if (r == 0) {
      break;
    } else {
      if (errno == EINTR) continue;
      return (total > 0) ? (ssize_t)total : -1;
    }
  }
  return (ssize_t)total;
}

#define HF_SOCK_FD_BASE 576
#define HF_MAX_SOCK_FDS 64
static inline int hf_is_sockfd(int fd) {
  return fd >= HF_SOCK_FD_BASE && fd < HF_SOCK_FD_BASE + HF_MAX_SOCK_FDS;
}

#define HF_EPOLL_FD_BASE 640
#define HF_MAX_EPOLL_FDS 32
static inline int hf_is_epollfd(int fd) {
  return fd >= HF_EPOLL_FD_BASE && fd < HF_EPOLL_FD_BASE + HF_MAX_EPOLL_FDS;
}

#define HF_EFD_FD_BASE 704
#define HF_MAX_EFD_FDS 64
static inline int hf_is_eventfd(int fd) {
  return fd >= HF_EFD_FD_BASE && fd < HF_EFD_FD_BASE + HF_MAX_EFD_FDS;
}

static int py_path_interesting(const char *p) {
  if (!p) return 0;
  return strstr(p, ".py") || strstr(p, ".zip") || strstr(p, ".so") ||
         strstr(p, "python") || strstr(p, "Python") || strstr(p, "zuzong");
}

#define BH3_MAX_WFD 64
typedef struct { int fd; char path[320]; } Bh3OpenWfd;
static Bh3OpenWfd g_bh3_wfd[BH3_MAX_WFD];
static Mutex      g_bh3_wfd_lock;

static void bh3_wfd_register(int fd, const char *path) {
  if (fd < 0 || !path || !path[0]) return;
  mutexLock(&g_bh3_wfd_lock);
  int free_slot = -1;
  for (int i = 0; i < BH3_MAX_WFD; i++) {
    if (g_bh3_wfd[i].fd == fd && g_bh3_wfd[i].path[0]) {
      snprintf(g_bh3_wfd[i].path, sizeof(g_bh3_wfd[i].path), "%s", path);
      mutexUnlock(&g_bh3_wfd_lock);
      return;
    }
    if (free_slot < 0 && !g_bh3_wfd[i].path[0]) free_slot = i;
  }
  if (free_slot >= 0) {
    g_bh3_wfd[free_slot].fd = fd;
    snprintf(g_bh3_wfd[free_slot].path, sizeof(g_bh3_wfd[free_slot].path), "%s", path);
  }
  mutexUnlock(&g_bh3_wfd_lock);
}

static void bh3_wfd_unregister(int fd) {
  if (fd < 0) return;
  mutexLock(&g_bh3_wfd_lock);
  for (int i = 0; i < BH3_MAX_WFD; i++) {
    if (g_bh3_wfd[i].path[0] && g_bh3_wfd[i].fd == fd) {
      g_bh3_wfd[i].fd = -1;
      g_bh3_wfd[i].path[0] = '\0';
    }
  }
  mutexUnlock(&g_bh3_wfd_lock);
}

static int bh3_wfd_find_by_path(const char *path) {
  if (!path || !path[0]) return -1;
  int found = -1;
  mutexLock(&g_bh3_wfd_lock);
  for (int i = 0; i < BH3_MAX_WFD; i++) {
    if (g_bh3_wfd[i].path[0] && strcmp(g_bh3_wfd[i].path, path) == 0) {
      found = g_bh3_wfd[i].fd;
      break;
    }
  }
  mutexUnlock(&g_bh3_wfd_lock);
  return found;
}

static int bh3_try_streaming_asb_fallback(const char *translated, char *out, size_t cap) {
  if (!translated || !out || cap == 0) return 0;
  const char *bn = strrchr(translated, '/');
  bn = bn ? bn + 1 : translated;
  if (!bn[0]) return 0;
  size_t blen = strlen(bn);
  int is_asb = (blen >= 4 && strcasecmp(bn + blen - 4, ".wmv") == 0) ||
               strcmp(bn, "Blocks_7_0.xmf") == 0 ||
               strcmp(bn, "asb.dat") == 0 ||
               strcmp(bn, "blockVerifiedVersion.txt") == 0;
  if (!is_asb) return 0;
  struct stat st;
  char sub[640];
  snprintf(sub, sizeof(sub), "files/StreamingAsb/android/%s", bn);
  if (hf_root_path(out, cap, sub) == 0 && stat(out, &st) == 0) return 1;
  if (blen > 36 && strcasecmp(bn + blen - 4, ".wmv") == 0) {
    snprintf(sub, sizeof(sub), "files/StreamingAsb/android/%s", bn + blen - 36);
    if (hf_root_path(out, cap, sub) == 0 && stat(out, &st) == 0) return 1;
  }
  return 0;
}

static int bh3_try_resources_fallback(const char *translated, char *out, size_t cap) {
  if (!translated || !out || cap == 0) return 0;
  if (bh3_try_streaming_asb_fallback(translated, out, cap)) return 1;
  char rel_buf[640];
  const char *fseg = strstr(translated, "/files/");
  const char *raw_rel = NULL;
  if (fseg) {
    raw_rel = fseg + 7;
  } else if (translated[0] != '/' && strncmp(translated, "sdmc:", 5) != 0) {
    raw_rel = translated;
  } else {
    return 0;
  }
  if (!raw_rel[0]) return 0;
  size_t rlen = strlen(raw_rel);
  if (rlen >= sizeof(rel_buf)) rlen = sizeof(rel_buf) - 1;
  memcpy(rel_buf, raw_rel, rlen);
  rel_buf[rlen] = '\0';
  while (rlen > 0 && (rel_buf[rlen - 1] == '/' || rel_buf[rlen - 1] == '\\')) {
    rel_buf[--rlen] = '\0';
  }
  if (!rel_buf[0]) return 0;
  char sub[640];
  struct stat st;
  if (strcmp(rel_buf, "il2cpp/Metadata") == 0) {
    if (hf_root_path(out, cap, "assets/bin/Data/Managed/Metadata") == 0 && stat(out, &st) == 0) return 1;
  }
  if (strcmp(rel_buf, "il2cpp/Metadata/global-metadata.dat") == 0) {
    if (hf_root_path(out, cap, "assets/bin/Data/Managed/Metadata/global-metadata.dat") == 0 && stat(out, &st) == 0) return 1;
    if (hf_root_path(out, cap, "assets/global-metadata.dat") == 0 && stat(out, &st) == 0) return 1;
  }
  snprintf(sub, sizeof(sub), "resources/%s", rel_buf);
  if (hf_root_path(out, cap, sub) == 0 && stat(out, &st) == 0) return 1;
  snprintf(sub, sizeof(sub), "resources/assets/%s", rel_buf);
  if (hf_root_path(out, cap, sub) == 0 && stat(out, &st) == 0) return 1;
  return 0;
}

static const char *hf_synthetic_proc(const char *path);

static void bh3_mkdir_parents(const char *m) {
  if (!m || !m[0]) return;
  char tmp[640];
  snprintf(tmp, sizeof(tmp), "%s", m);
  char *start = tmp;
  if (strncmp(start, "sdmc:/", 6) == 0) start += 6;
  else if (start[0] == '/') start += 1;
  for (char *q = start; *q; q++) {
    if (*q == '/') {
      *q = '\0';
      if (tmp[0]) mkdir(tmp, 0755);
      *q = '/';
    }
  }
}

int hf_open(const char *p, int bionic_flags, ...) {
  int sfd = fakefd_open_special(p);
  if (sfd >= 0) {
    if (g_hf_py_trace && g_py_trace_left > 0) {
      g_py_trace_left--;
      hf_log_printf("[py] open(%s, 0x%x) -> fakefd=0x%x\n", p ? p : "?", bionic_flags, sfd);
    }
    return sfd;
  }
  const char *synth = hf_synthetic_proc(p);
  if (synth && synth[0]) {
    char spath[640];
    const char *kind = strstr(p, "maps") ? "maps" :
                       strstr(p, "cmdline") ? "cmdline" :
                       strstr(p, "status") ? "status" :
                       strstr(p, "meminfo") ? "meminfo" : "proc";
    char rel[64];
    snprintf(rel, sizeof(rel), "cache/proc_%s.txt", kind);
    if (hf_root_path(spath, sizeof(spath), rel) == 0) {
      FILE *wf = fopen(spath, "wb");
      if (wf) {
        fwrite(synth, 1, strlen(synth), wf);
        fclose(wf);
      }
      int fd = open(spath, O_RDONLY);
      if (fd >= 0) return fd;
    }
  }
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  int nf = translate_open_flags(bionic_flags);
  mode_t md = 0666;
  if (bionic_flags & BIONIC_O_CREAT) {
    va_list ap;
    va_start(ap, bionic_flags);
    md = (mode_t)va_arg(ap, int);
    va_end(ap);
  }
  int is_ro_open = ((bionic_flags & BIONIC_O_ACCMODE) == BIONIC_O_RDONLY &&
                    !(bionic_flags & (BIONIC_O_CREAT | BIONIC_O_TRUNC)));
  int fd = -1;
  int skip_open = 0;
  if (is_ro_open && is_poolable_asset_path(m)) {
    int v_err = 0;
    int vfd = vfd_open_readonly(m, &v_err);
    if (vfd >= HF_VFD_BASE) return vfd;
    if (vfd == -1) { errno = v_err; skip_open = 1; }
  } else if (!is_ro_open) {
    mutexLock(&g_pread_lock);
    vfd_evict_path_locked(bh3_fnv1a64(m), neg_stat_hash2(m));
    pcache_invalidate_path_locked(bh3_fnv1a64(m));
    mutexUnlock(&g_pread_lock);
  }
  if (!skip_open) {
    u64 op_t0 = armGetSystemTick();
    fd = open(m, nf, md);
    __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - op_t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_io_opens, 1, __ATOMIC_RELAXED);
  }
  if (fd < 0 && errno == ENOENT && (bionic_flags & BIONIC_O_CREAT)) {
    bh3_mkdir_parents(m);
    fd = open(m, nf, md);
  }
  if (fd < 0 && (bionic_flags & BIONIC_O_ACCMODE) == BIONIC_O_RDONLY) {
    char res_alt[640];
    if (bh3_try_resources_fallback(m, res_alt, sizeof(res_alt))) {
      fd = open(res_alt, O_RDONLY);
      if (fd >= 0) {
        static int s_rfb = 0;
        if (s_rfb++ < 25) hf_log_printf("[io/RES-FB] open(%s) -> %s fd=%d\n", p ? p : "?", res_alt, fd);
      }
    }
    if (fd < 0 && apkfs_ready()) {
      char arel[512];
      if (apkfs_extract_asset_rel(p, arel, sizeof(arel))) {
        int afd = apkfs_open(arel);
        if (afd >= 0) {
          static int s_apk = 0;
          if (s_apk++ < 25) hf_log_printf("[apkfs] open(%s -> %s) fd=0x%x\n", p ? p : "?", arel, afd);
          return afd;
        }
      }
    }
  }
  if (fd >= 0) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(fd, 0);
    if (!is_ro_open) pcache_invalidate_path_locked(bh3_fnv1a64(m));
    if (fd < 1024 && is_ro_open) {
      g_ro_fd[fd] = 1;
      g_ro_pos[fd] = 0;
    }
    mutexUnlock(&g_pread_lock);
    if (fd < 1024) g_bh3_fd_ino[fd] = bh3_fnv1a64(m);
    if (!is_ro_open) {
      bh3_wfd_register(fd, m);
    }
  }
  if (fd >= 0 && (bionic_flags & BIONIC_O_CREAT)) neg_stat_invalidate_all();
  if (fd < 0 && (errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == EIO)) {
    hf_log_printf("[io/ERR-LIMIT] open(%s) FAILED errno=%d\n", m, errno);
  }
  {
    static int s_hifd = 0;
    if (fd >= 200 && s_hifd++ < 20) {
      hf_log_printf("[io/HI-FD] open(%s flags=0x%x) -> fd=%d\n", m, bionic_flags, fd);
    }
  }
  if (fd >= 0 && strstr(m, "zuzong_offline.log")) g_zuzong_log_fd = fd;
  if (fd >= 0 && strstr(m, "MF.log")) g_mf_log_fd = fd;
  io_ring_push("open(%s flags=0x%x) -> %d err=%d", m, bionic_flags, fd, errno);
  if (g_hf_py_trace && g_py_trace_left > 0) {
    g_py_trace_left--;
    hf_log_printf("[py] open(%s, 0x%x) -> fd=%d err=%d\n", m, bionic_flags, fd, errno);
  } else if (fd < 0) {
    static int s_omiss = 0;
    if (s_omiss++ < 40) hf_log_printf("[io/MISS] open(%s, 0x%x) -> -1 (errno=%d)\n", m, bionic_flags, errno);
  } else {
    static int s_ohit = 0;
    if (s_ohit++ < 40) hf_log_printf("[io/OK] open(%s, 0x%x) -> fd=%d\n", m, bionic_flags, fd);
  }
  return fd;
}

int hf_openat(int dirfd, const char *p, int bionic_flags, ...) {
  (void)dirfd;
  int sfd = fakefd_open_special(p);
  if (sfd >= 0) {
    if (g_hf_py_trace && g_py_trace_left > 0) {
      g_py_trace_left--;
      hf_log_printf("[py] openat(%s, 0x%x) -> fakefd=0x%x\n", p ? p : "?", bionic_flags, sfd);
    }
    return sfd;
  }
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  int nf = translate_open_flags(bionic_flags);
  mode_t md = 0666;
  if (bionic_flags & BIONIC_O_CREAT) {
    va_list ap;
    va_start(ap, bionic_flags);
    md = (mode_t)va_arg(ap, int);
    va_end(ap);
  }
  int is_ro_open = ((bionic_flags & BIONIC_O_ACCMODE) == BIONIC_O_RDONLY &&
                    !(bionic_flags & (BIONIC_O_CREAT | BIONIC_O_TRUNC)));
  int fd = -1;
  int skip_open = 0;
  if (is_ro_open && is_poolable_asset_path(m)) {
    int v_err = 0;
    int vfd = vfd_open_readonly(m, &v_err);
    if (vfd >= HF_VFD_BASE) return vfd;
    if (vfd == -1) { errno = v_err; skip_open = 1; }
  } else if (!is_ro_open) {
    mutexLock(&g_pread_lock);
    vfd_evict_path_locked(bh3_fnv1a64(m), neg_stat_hash2(m));
    pcache_invalidate_path_locked(bh3_fnv1a64(m));
    mutexUnlock(&g_pread_lock);
  }
  if (!skip_open) {
    u64 op_t0 = armGetSystemTick();
    fd = open(m, nf, md);
    __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - op_t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_io_opens, 1, __ATOMIC_RELAXED);
  }
  if (fd < 0 && errno == ENOENT && (bionic_flags & BIONIC_O_CREAT)) {
    bh3_mkdir_parents(m);
    fd = open(m, nf, md);
  }
  if (fd < 0 && (bionic_flags & BIONIC_O_ACCMODE) == BIONIC_O_RDONLY) {
    char res_alt[640];
    if (bh3_try_resources_fallback(m, res_alt, sizeof(res_alt))) {
      fd = open(res_alt, O_RDONLY);
    }
    if (fd < 0 && apkfs_ready()) {
      char arel[512];
      if (apkfs_extract_asset_rel(p, arel, sizeof(arel))) {
        int afd = apkfs_open(arel);
        if (afd >= 0) return afd;
      }
    }
  }
  if (fd >= 0) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(fd, 0);
    if (!is_ro_open) pcache_invalidate_path_locked(bh3_fnv1a64(m));
    if (fd < 1024 && is_ro_open) {
      g_ro_fd[fd] = 1;
      g_ro_pos[fd] = 0;
    }
    mutexUnlock(&g_pread_lock);
    if (fd < 1024) g_bh3_fd_ino[fd] = bh3_fnv1a64(m);
    if (!is_ro_open) {
      bh3_wfd_register(fd, m);
    }
  }
  if (fd >= 0 && (bionic_flags & BIONIC_O_CREAT)) neg_stat_invalidate_all();
  if (fd < 0 && (errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == EIO)) {
    hf_log_printf("[io/ERR-LIMIT] open(%s) FAILED errno=%d\n", m, errno);
  }
  {
    static int s_hifd = 0;
    if (fd >= 200 && s_hifd++ < 20) {
      hf_log_printf("[io/HI-FD] open(%s flags=0x%x) -> fd=%d\n", m, bionic_flags, fd);
    }
  }
  if (fd >= 0 && strstr(m, "zuzong_offline.log")) g_zuzong_log_fd = fd;
  if (fd >= 0 && strstr(m, "MF.log")) g_mf_log_fd = fd;
  io_ring_push("open(%s flags=0x%x) -> %d err=%d", m, bionic_flags, fd, errno);
  if (g_hf_py_trace && g_py_trace_left > 0) {
    g_py_trace_left--;
    hf_log_printf("[py] openat(%s, 0x%x) -> fd=%d err=%d\n", m, bionic_flags, fd, errno);
  } else if (fd < 0) {
    static int s_omiss = 0;
    if (s_omiss++ < 40) hf_log_printf("[io/MISS] open(%s, 0x%x) -> -1 (errno=%d)\n", m, bionic_flags, errno);
  } else {
    static int s_ohit = 0;
    if (s_ohit++ < 40) hf_log_printf("[io/OK] open(%s, 0x%x) -> fd=%d\n", m, bionic_flags, fd);
  }
  return fd;
}

int hf_open_2(const char *p, int bionic_flags) {
  int sfd = fakefd_open_special(p);
  if (sfd >= 0) return sfd;
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  int is_ro_open = ((bionic_flags & BIONIC_O_ACCMODE) == BIONIC_O_RDONLY &&
                    !(bionic_flags & (BIONIC_O_CREAT | BIONIC_O_TRUNC)));
  int fd = -1;
  int skip_open = 0;
  if (is_ro_open && is_poolable_asset_path(m)) {
    int v_err = 0;
    int vfd = vfd_open_readonly(m, &v_err);
    if (vfd >= HF_VFD_BASE) return vfd;
    if (vfd == -1) { errno = v_err; skip_open = 1; }
  } else if (!is_ro_open) {
    mutexLock(&g_pread_lock);
    vfd_evict_path_locked(bh3_fnv1a64(m), neg_stat_hash2(m));
    pcache_invalidate_path_locked(bh3_fnv1a64(m));
    mutexUnlock(&g_pread_lock);
  }
  if (!skip_open) {
    u64 op_t0 = armGetSystemTick();
    fd = open(m, translate_open_flags(bionic_flags), 0666);
    __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - op_t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_io_opens, 1, __ATOMIC_RELAXED);
  }
  if (fd < 0 && errno == ENOENT && (bionic_flags & BIONIC_O_CREAT)) {
    bh3_mkdir_parents(m);
    fd = open(m, translate_open_flags(bionic_flags), 0666);
  }
  if (fd >= 0) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(fd, 0);
    if (!is_ro_open) pcache_invalidate_path_locked(bh3_fnv1a64(m));
    if (fd < 1024 && is_ro_open) {
      g_ro_fd[fd] = 1;
      g_ro_pos[fd] = 0;
    }
    mutexUnlock(&g_pread_lock);
    if (fd < 1024) g_bh3_fd_ino[fd] = bh3_fnv1a64(m);
    if (!is_ro_open) {
      bh3_wfd_register(fd, m);
    }
  }
  if (fd < 0 && (errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == EIO)) {
    hf_log_printf("[io/ERR-LIMIT] open_2(%s) FAILED errno=%d\n", m, errno);
  }
  if (fd >= 0 && (bionic_flags & BIONIC_O_CREAT)) neg_stat_invalidate_all();
  return fd;
}

int hf_stat(const char *p, struct hf_bionic_stat *st) {
  if (!p || !st) { errno = EINVAL; return -1; }
  if (strcmp(p, "/__nx_ui_poll_plus__") == 0) {
    if (hf_ndk_consume_ui_evt(1)) {
      memset(st, 0, sizeof(*st));
      st->st_mode = S_IFREG | 0666;
      return 0;
    }
    errno = ENOENT;
    return -1;
  }
  if (strcmp(p, "/__nx_ui_poll_minus__") == 0) {
    if (hf_ndk_consume_ui_evt(2)) {
      memset(st, 0, sizeof(*st));
      st->st_mode = S_IFREG | 0666;
      return 0;
    }
    errno = ENOENT;
    return -1;
  }
  if (strcmp(p, "/__nx_ui_tap_shop__") == 0) {
    hf_ndk_trigger_ui_tap(1);
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | 0666;
    return 0;
  }
  if (strcmp(p, "/__nx_ui_tap_setting__") == 0) {
    hf_ndk_trigger_ui_tap(2);
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | 0666;
    return 0;
  }
  if (strcmp(p, "/__nx_ui_poll_x__") == 0) {
    if (hf_ndk_consume_ui_evt(3)) {
      memset(st, 0, sizeof(*st));
      st->st_mode = S_IFREG | 0666;
      return 0;
    }
    errno = ENOENT;
    return -1;
  }
  if (strcmp(p, "/__nx_ui_tap_x__") == 0) {
    hf_ndk_trigger_ui_tap(3);
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | 0666;
    return 0;
  }
  if (strcmp(p, "/dev/urandom") == 0 || strcmp(p, "/dev/random") == 0 || strcmp(p, "/dev/null") == 0) {
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR | 0666;
    st->st_nlink = 1;
    st->st_blksize = 4096;
    st->st_rdev = 0x0109;
    return 0;
  }
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  bh3_prewarm_stat_cache_once();
  if (neg_stat_lookup(m)) {
    errno = ENOENT;
    return -1;
  }
  if (pos_stat_lookup(m, st)) return 0;
  hf_ryujinx_tls_guard[0] = 0;
  struct stat nst;
  int from_wfd = 0;
  u64 st_t0 = armGetSystemTick();
  int r = stat(m, &nst);
  __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - st_t0, __ATOMIC_RELAXED);
  __atomic_add_fetch(&g_io_stats, 1, __ATOMIC_RELAXED);
  if (r != 0) {
    int wfd = bh3_wfd_find_by_path(m);
    if (wfd >= 0 && fstat(wfd, &nst) == 0) {
      r = 0;
      from_wfd = 1;
    }
  }
  if (r != 0) {
    char res_alt[640];
    if (bh3_try_resources_fallback(m, res_alt, sizeof(res_alt)) && stat(res_alt, &nst) == 0) {
      r = 0;
    }
  }
  if (r != 0 && apkfs_ready()) {
    char arel[512];
    if (apkfs_extract_asset_rel(p, arel, sizeof(arel))) {
      uint64_t aoff = 0, asz = 0;
      if (apkfs_lookup(arel, &aoff, &asz)) {
        memset(st, 0, sizeof(*st));
        st->st_mode = S_IFREG | 0444;
        st->st_nlink = 1;
        st->st_size = (int64_t)asz;
        st->st_blksize = 4096;
        return 0;
      }
      if (apkfs_has_dir(arel)) {
        memset(st, 0, sizeof(*st));
        st->st_mode = S_IFDIR | 0555;
        st->st_nlink = 2;
        st->st_blksize = 4096;
        return 0;
      }
    }
  }
  if (p && strstr(p, ".wmv")) {
    static int s_wmv_log = 0;
    if (s_wmv_log++ < 15) {
      hf_log_printf("[io/WMV] stat(p='%s' -> m='%s') r=%d sz=%lld\n",
                    p, m, r, (long long)(r == 0 ? nst.st_size : -1));
    }
  }
  if (r == 0) {
    convert_stat(&nst, st);
    if (st->st_dev == 0) st->st_dev = 1;
    if (st->st_ino == 0) st->st_ino = bh3_fnv1a64(m);
    if (!from_wfd && bh3_wfd_find_by_path(m) < 0) pos_stat_insert(m, &nst, st->st_ino);
    if (g_hf_py_trace && g_py_trace_left > 0) {
      g_py_trace_left--;
      hf_log_printf("[py] stat(%s) -> sz=%lld\n", m, (long long)nst.st_size);
    } else {
      static int s_shit = 0;
      if (s_shit++ < 25) hf_log_printf("[io/OK] stat(%s) -> sz=%lld\n", m, (long long)nst.st_size);
    }
  } else {
    if (errno == ENOENT) neg_stat_insert(m);
    if (g_hf_py_trace && g_py_trace_left > 0 && py_path_interesting(m) &&
        !strstr(m, "ue_site.py") && !strstr(m, "zuzong_offline.py")) {
      g_py_trace_left--;
      hf_log_printf("[py/MISS] stat(%s)\n", m);
    } else if (!strstr(m, "ue_site.py") && !strstr(m, "zuzong_offline.py")) {
      static int s_smiss = 0;
      if (s_smiss++ < 40) hf_log_printf("[io/MISS] stat(%s)\n", m);
    }
  }
  return r;
}

int hf_lstat(const char *p, struct hf_bionic_stat *st) {
  return hf_stat(p, st);
}

int hf_fstat(int fd, struct hf_bionic_stat *st) {
  if (!st) { errno = EINVAL; return -1; }
  if (apkfs_is_fd(fd)) {
    uint64_t sz = 0;
    if (apkfs_fstat_size(fd, &sz) == 0) {
      memset(st, 0, sizeof(*st));
      st->st_mode = S_IFREG | 0444;
      st->st_nlink = 1;
      st->st_size = (int64_t)sz;
      st->st_blksize = 4096;
      return 0;
    }
    errno = EBADF;
    return -1;
  }
  if (fd == 0 || fd == 1 || fd == 2) {
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR | 0666;
    st->st_nlink = 1;
    st->st_blksize = 4096;
    return 0;
  }
  if (hf_is_vfd(fd)) {
    mutexLock(&g_pread_lock);
    int hi = fd - HF_VFD_BASE;
    if (!g_vfd_handles[hi].used) {
      mutexUnlock(&g_pread_lock);
      errno = EBADF;
      return -1;
    }
    HfVfdPoolSlot *sl = &g_vfd_pool[g_vfd_handles[hi].pool_idx];
    memset(st, 0, sizeof(*st));
    st->st_dev = 1;
    st->st_ino = sl->h1;
    st->st_mode = S_IFREG | 0444;
    st->st_nlink = 1;
    st->st_size = sl->size;
    st->st_blksize = 4096;
    st->st_blocks = (sl->size + 511LL) / 512LL;
    mutexUnlock(&g_pread_lock);
    return 0;
  }
  if (hf_fakefd_is_fake(fd)) return fakefd_fstat_special(fd, st);
  if (bh3_vloop_is_fd(fd) || hf_is_sockfd(fd)) {
    memset(st, 0, sizeof(*st));
    st->st_mode = 0140777u; /* S_IFSOCK | 0777 */
    st->st_nlink = 1;
    st->st_blksize = 4096;
    return 0;
  }
  if (hf_is_epollfd(fd) || hf_is_eventfd(fd)) {
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR | 0666;
    st->st_nlink = 1;
    st->st_blksize = 4096;
    return 0;
  }
  struct stat nst;
  memset(&nst, 0, sizeof(nst));
  int r = fstat(fd, &nst);
  if (r == 0) {
    convert_stat(&nst, st);
    if (st->st_dev == 0) st->st_dev = 1;
    if (st->st_ino == 0) {
      st->st_ino = (fd >= 0 && fd < 1024 && g_bh3_fd_ino[fd])
                       ? g_bh3_fd_ino[fd]
                       : (0x10000000ULL + (uint64_t)(unsigned)fd);
    }
  }
  static int s_fs = 0;
  if (r != 0 || s_fs++ < 10) {
    hf_log_printf("[io] fstat(fd=%d) -> r=%d sz=%lld\n", fd, r, (long long)(r == 0 ? nst.st_size : 0));
  }
  return r;
}

int hf_fstatat(int dirfd, const char *p, struct hf_bionic_stat *st, int flags) {
  (void)dirfd; (void)flags;
  return hf_stat(p, st);
}

void *hf_opendir(const char *p) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  void *d = opendir(m);
  if (!d) {
    char res_alt[640];
    if (bh3_try_resources_fallback(m, res_alt, sizeof(res_alt))) {
      d = opendir(res_alt);
      if (d) {
        static int s_odfb = 0;
        if (s_odfb++ < 25) hf_log_printf("[io/RES-FB] opendir(%s) -> %s\n", p ? p : "?", res_alt);
      }
    }
  }
  if (!d && (errno == EMFILE || errno == ENFILE || errno == ENOMEM)) {
    hf_log_printf("[io/ERR-LIMIT] opendir(%s) FAILED errno=%d\n", m, errno);
  }
  if (g_hf_py_trace && g_py_trace_left > 0) {
    g_py_trace_left--;
    hf_log_printf("[py] opendir(%s) -> %p\n", m, d);
  }
  return d;
}

void *hf_readdir(void *dirp) {
  if (!dirp) return NULL;
  struct dirent *e = readdir((DIR *)dirp);
  if (!e) return NULL;
  static struct hf_bionic_dirent out;
  memset(&out, 0, sizeof(out));
  out.d_ino = (uint64_t)e->d_ino;
  if (out.d_ino == 0) out.d_ino = bh3_fnv1a64(e->d_name);
  out.d_reclen = (uint16_t)sizeof(out);
  out.d_type = (uint8_t)e->d_type;
  snprintf(out.d_name, sizeof(out.d_name), "%s", e->d_name);
  return &out;
}

ssize_t hf_readlink(const char *path, char *buf, size_t bufsiz) {
  if (path && strncmp(path, "/proc/", 6) == 0 && strstr(path, "/exe")) {
    static const char kExe[] = "/system/bin/app_process64";
    size_t n = sizeof(kExe) - 1;
    if (buf && bufsiz > 0) {
      if (n > bufsiz) n = bufsiz;
      memcpy(buf, kExe, n);
    }
    return (ssize_t)n;
  }
  errno = 22; /* Bionic EINVAL */
  return -1;
}

int hf_access(const char *p, int mode) {
  if (!p) { errno = EINVAL; return -1; }
  if (strncmp(p, "/proc/", 6) == 0 &&
      (strstr(p, "/exe") || strstr(p, "/cmdline") || strstr(p, "/status") || strstr(p, "/maps"))) {
    return 0;
  }
  if (strcmp(p, "/__nx_ui_poll_plus__") == 0) {
    if (hf_ndk_consume_ui_evt(1)) return 0;
    errno = ENOENT;
    return -1;
  }
  if (strcmp(p, "/__nx_ui_poll_minus__") == 0) {
    if (hf_ndk_consume_ui_evt(2)) return 0;
    errno = ENOENT;
    return -1;
  }
  if (strcmp(p, "/__nx_ui_tap_shop__") == 0) {
    hf_ndk_trigger_ui_tap(1);
    return 0;
  }
  if (strcmp(p, "/__nx_ui_tap_setting__") == 0) {
    hf_ndk_trigger_ui_tap(2);
    return 0;
  }
  if (strcmp(p, "/__nx_ui_poll_x__") == 0) {
    if (hf_ndk_consume_ui_evt(3)) return 0;
    errno = ENOENT;
    return -1;
  }
  if (strcmp(p, "/__nx_ui_tap_x__") == 0) {
    hf_ndk_trigger_ui_tap(3);
    return 0;
  }
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  if ((mode == F_OK || mode == R_OK) && neg_stat_lookup(m)) {
    errno = ENOENT;
    return -1;
  }
  if ((mode == F_OK || mode == R_OK) && pos_stat_lookup(m, NULL)) return 0;
  int r = access(m, mode);
  if (r != 0 && bh3_wfd_find_by_path(m) >= 0) {
    r = 0;
  }
  if (r != 0 && (mode == F_OK || mode == R_OK)) {
    const char *bang = strstr(m, ".apk!");
    if (bang && apkfs_ready()) {
      const char *rel = bang + 5;
      while (*rel == '/') rel++;
      uint64_t off = 0, sz = 0;
      if (apkfs_lookup(rel, &off, &sz) || apkfs_has_dir(rel)) {
        return 0;
      }
    }
    char res_alt[640];
    if (bh3_try_resources_fallback(m, res_alt, sizeof(res_alt)) && access(res_alt, mode) == 0) {
      r = 0;
    }
  }
  if (r != 0) {
    if (errno == ENOENT && (mode == F_OK || mode == R_OK)) neg_stat_insert(m);
    static int s_amiss = 0;
    if (s_amiss++ < 25) hf_log_printf("[io/MISS] access(%s)\n", m);
  }
  return r;
}

int hf_mkdir(const char *p, unsigned mode) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  int r = mkdir(m, (mode_t)mode);
  if (r != 0 && errno == ENOENT) {
    /* Parent directory may be missing (e.g. files/Data/patch shadowing resources/Data) */
    bh3_mkdir_parents(m);
    r = mkdir(m, (mode_t)mode);
  }
  if (r == 0) neg_stat_invalidate_all();
  return r;
}

int hf_mkdirat(int dirfd, const char *p, unsigned mode) {
  (void)dirfd;
  return hf_mkdir(p, mode);
}

int hf_remove(const char *p) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  int r = remove(m);
  if (r == 0) neg_stat_invalidate_all();
  return r;
}

int hf_rename(const char *a, const char *b) {
  char ma[640], mb[640];
  hf_translate_path(a, ma, sizeof(ma));
  hf_translate_path(b, mb, sizeof(mb));
  mutexLock(&g_pread_lock);
  vfd_evict_path_locked(bh3_fnv1a64(ma), neg_stat_hash2(ma));
  vfd_evict_path_locked(bh3_fnv1a64(mb), neg_stat_hash2(mb));
  pcache_invalidate_path_locked(bh3_fnv1a64(ma));
  pcache_invalidate_path_locked(bh3_fnv1a64(mb));
  mutexUnlock(&g_pread_lock);
  if (rename(ma, mb) == 0) { neg_stat_invalidate_all(); return 0; }
  /* Horizon OS does not overwrite existing destinations; displace old file */
  struct stat st;
  if (stat(mb, &st) == 0) {
    char aside[700];
    snprintf(aside, sizeof(aside), "%s.rnold", mb);
    remove(aside);
    if (rename(mb, aside) == 0) {
      if (rename(ma, mb) == 0) {
        remove(aside);
        neg_stat_invalidate_all();
        return 0;
      }
      rename(aside, mb);
    }
  }
  return -1;
}

int hf_renameat(int da, const char *a, int db, const char *b) {
  (void)da; (void)db;
  return hf_rename(a, b);
}

int hf_unlink(const char *p) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  mutexLock(&g_pread_lock);
  vfd_evict_path_locked(bh3_fnv1a64(m), neg_stat_hash2(m));
  pcache_invalidate_path_locked(bh3_fnv1a64(m));
  mutexUnlock(&g_pread_lock);
  int r = unlink(m);
  if (r == 0) neg_stat_invalidate_all();
  return r;
}

int hf_unlinkat(int dirfd, const char *p, int flags) {
  (void)dirfd; (void)flags;
  return hf_unlink(p);
}

int hf_rmdir(const char *p) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  int r = rmdir(m);
  if (r == 0) neg_stat_invalidate_all();
  return r;
}

char *hf_realpath(const char *p, char *res) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  if (res) {
    strncpy(res, m, 639);
    res[639] = '\0';
    return res;
  }
  return strdup(m);
}

int hf_chdir(const char *p) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  return chdir(m);
}

/* =========================================================================
 * Bionic Clock Translation
 * Linux/Android: REALTIME=0, MONOTONIC=1, PROCESS=2, THREAD=3,
 *                MONOTONIC_RAW=4, REALTIME_COARSE=5, MONOTONIC_COARSE=6, BOOTTIME=7
 * Newlib/libnx:  CLOCK_REALTIME=1, CLOCK_MONOTONIC=4
 * ========================================================================= */
static clockid_t map_bionic_clock(int bionic_clk) {
  switch (bionic_clk) {
    case 0:
    case 5:
      return CLOCK_REALTIME;
    default:
      return CLOCK_MONOTONIC;
  }
}

int hf_clock_gettime(int bionic_clk, struct timespec *ts) {
  return clock_gettime(map_bionic_clock(bionic_clk), ts);
}

int hf_clock_getres(int bionic_clk, struct timespec *ts) {
  return clock_getres(map_bionic_clock(bionic_clk), ts);
}

_Static_assert(sizeof(struct hf_bionic_tm) == 56, "Bionic AArch64 struct tm must be 56 bytes");

static void hf_fill_bionic_tm(struct hf_bionic_tm *dst, const struct tm *src) {
  dst->tm_sec    = src->tm_sec;
  dst->tm_min    = src->tm_min;
  dst->tm_hour   = src->tm_hour;
  dst->tm_mday   = src->tm_mday;
  dst->tm_mon    = src->tm_mon;
  dst->tm_year   = src->tm_year;
  dst->tm_wday   = src->tm_wday;
  dst->tm_yday   = src->tm_yday;
  dst->tm_isdst  = src->tm_isdst;
  dst->_pad      = 0;
  dst->tm_gmtoff = 0;
  dst->tm_zone   = "UTC";
}

struct hf_bionic_tm *hf_gmtime_r(const time_t *t, struct hf_bionic_tm *out) {
  struct tm tmp;
  if (!t || !out || !gmtime_r(t, &tmp)) return NULL;
  hf_fill_bionic_tm(out, &tmp);
  return out;
}

struct hf_bionic_tm *hf_gmtime(const time_t *t) {
  static _Thread_local struct hf_bionic_tm s_gm_tm;
  return hf_gmtime_r(t, &s_gm_tm);
}

struct hf_bionic_tm *hf_localtime_r(const time_t *t, struct hf_bionic_tm *out) {
  struct tm tmp;
  if (!t || !out || !localtime_r(t, &tmp)) return NULL;
  hf_fill_bionic_tm(out, &tmp);
  return out;
}

struct hf_bionic_tm *hf_localtime(const time_t *t) {
  static _Thread_local struct hf_bionic_tm s_loc_tm;
  return hf_localtime_r(t, &s_loc_tm);
}

/* =========================================================================
 * Bionic Locale (non-NULL fake C locale handle)
 * ========================================================================= */
void *hf_newlocale(int mask, const char *locale, void *base) {
  (void)mask; (void)locale; (void)base;
  return (void *)(uintptr_t)1;
}

void hf_freelocale(void *loc) { (void)loc; }

void *hf_uselocale(void *loc) {
  (void)loc;
  return (void *)(uintptr_t)1;
}

/* =========================================================================
 * Synthetic /proc and /sys files for Android UE4.25 (live Switch memory)
 * ========================================================================= */
static void hf_live_mem_bytes(uint64_t *total_out, uint64_t *used_out, uint64_t *avail_out) {
  u64 total = 0;
  if (R_FAILED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) || total == 0) {
    total = 3072ULL * 1024ULL * 1024ULL;
  }
  struct mallinfo mi = mallinfo();
  uint64_t used = (uint64_t)(uint32_t)mi.uordblks;
  /* Report 2.25 GB physical total (< 3 GB bucket) and 589 MB reserve so UE4.25
   * stays on its 2 GB Android memory tier and trims aggressively before 3.19 GB. */
  uint64_t rep_total = (total > (2304ULL << 20)) ? (2304ULL << 20) : total;
  const uint64_t reserve = 589ULL * 1024ULL * 1024ULL;
  uint64_t usable = (total > reserve) ? (total - reserve) : total;
  uint64_t avail = (usable > used) ? (usable - used) : (16ULL * 1024ULL * 1024ULL);
  if (total_out) *total_out = rep_total;
  if (used_out)  *used_out  = used;
  if (avail_out) *avail_out = avail;
}

static Mutex    g_proc_ring_lock;
static char     g_proc_ring[8][512];
static unsigned g_proc_ring_idx = 0;

static char g_proc_maps_buf[16384];
extern int hf_so_format_proc_maps(char *buf, size_t cap);

static const char *hf_synthetic_proc(const char *path) {
  if (!path) return NULL;
  if (strstr(path, "/cmdline")) return "com.miHoYo.bh3global";
  if (strstr(path, "/proc/") && strstr(path, "/maps")) {
    hf_so_format_proc_maps(g_proc_maps_buf, sizeof(g_proc_maps_buf));
    return g_proc_maps_buf;
  }
  if (strcmp(path, "/proc/self/stat") == 0 ||
      (strncmp(path, "/proc/", 6) == 0 && strstr(path, "/stat") && !strstr(path, "/status"))) {
    uintptr_t cur_sp = 0;
    __asm__ volatile("mov %0, sp" : "=r"(cur_sp));
    MemoryInfo mi;
    u32 pageinfo = 0;
    uintptr_t stack_top = (cur_sp + 0x1000u) & ~0xfffu;
    if (R_SUCCEEDED(svcQueryMemory(&mi, &pageinfo, cur_sp)) && mi.size > 0) {
      stack_top = (uintptr_t)(mi.addr + mi.size);
    }
    uint64_t total = 0, used = 0, avail = 0;
    hf_live_mem_bytes(&total, &used, &avail);
    mutexLock(&g_proc_ring_lock);
    char *slot = g_proc_ring[(g_proc_ring_idx++) & 7u];
    /* 28 fields: field 28 is startstack (decimal unsigned long) */
    snprintf(slot, sizeof(g_proc_ring[0]),
             "1000 (Honkai3rd) R 1 1000 1000 0 -1 4194304 "
             "0 0 0 0 0 0 0 0 20 0 4 0 0 %llu %llu 18446744073709551615 "
             "0 0 %llu 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
             (unsigned long long)total,
             (unsigned long long)(used / 4096ULL),
             (unsigned long long)stack_top);
    mutexUnlock(&g_proc_ring_lock);
    return slot;
  }
  if (strcmp(path, "/proc/self/status") == 0) {
    uint64_t total = 0, used = 0, avail = 0;
    hf_live_mem_bytes(&total, &used, &avail);
    uint64_t used_kb = used / 1024ULL;
    uint64_t tot_kb  = total / 1024ULL;
    mutexLock(&g_proc_ring_lock);
    char *slot = g_proc_ring[(g_proc_ring_idx++) & 7u];
    snprintf(slot, sizeof(g_proc_ring[0]),
             "Name:\tHonkai3rd\n"
             "State:\tR (running)\n"
             "Tgid:\t1000\n"
             "Pid:\t1000\n"
             "PPid:\t1\n"
             "TracerPid:\t0\n"
             "VmPeak:\t%8llu kB\n"
             "VmSize:\t%8llu kB\n"
             "VmRSS:\t%8llu kB\n"
             "VmData:\t%8llu kB\n"
             "Threads:\t4\n",
             (unsigned long long)tot_kb,
             (unsigned long long)tot_kb,
             (unsigned long long)used_kb,
             (unsigned long long)used_kb);
    mutexUnlock(&g_proc_ring_lock);
    return slot;
  }
  if (strcmp(path, "/proc/meminfo") == 0) {
    uint64_t total = 0, used = 0, avail = 0;
    hf_live_mem_bytes(&total, &used, &avail);
    uint64_t tot_kb   = total / 1024ULL;
    uint64_t avail_kb = avail / 1024ULL;
    mutexLock(&g_proc_ring_lock);
    char *slot = g_proc_ring[(g_proc_ring_idx++) & 7u];
    snprintf(slot, sizeof(g_proc_ring[0]),
             "MemTotal:       %8llu kB\n"
             "MemFree:        %8llu kB\n"
             "MemAvailable:   %8llu kB\n"
             "Buffers:               0 kB\n"
             "Cached:            65536 kB\n"
             "SwapTotal:             0 kB\n"
             "SwapFree:              0 kB\n",
             (unsigned long long)tot_kb,
             (unsigned long long)avail_kb,
             (unsigned long long)avail_kb);
    mutexUnlock(&g_proc_ring_lock);
    return slot;
  }
  if (strcmp(path, "/proc/cpuinfo") == 0) {
    return "processor\t: 0\nprocessor\t: 1\nprocessor\t: 2\n"
           "Features\t: fp asimd aes pmull sha1 sha2 crc32\n"
           "CPU implementer\t: 0x41\nCPU architecture: 8\nCPU variant\t: 0x1\n"
           "CPU part\t: 0xd07\nCPU revision\t: 1\n"
           "Hardware\t: Tegra210\n";
  }
  if (strcmp(path, "/proc/self/cmdline") == 0) {
    return "com.miHoYo.bh3global";
  }
  if (strcmp(path, "/proc/self/maps") == 0) {
    hf_so_format_proc_maps(g_proc_maps_buf, sizeof(g_proc_maps_buf));
    return g_proc_maps_buf;
  }
  if (strstr(path, "cpu_capacity")) return "1024\n";
  if (strstr(path, "cpuinfo_max_freq") || strstr(path, "scaling_max_freq")) return "1785000\n";
  if (strstr(path, "cpuinfo_min_freq") || strstr(path, "scaling_min_freq")) return "1020000\n";
  if (strstr(path, "/cpu/possible") || strstr(path, "/cpu/present") || strstr(path, "/cpu/online"))
    return "0-2\n";
  if (strncmp(path, "/proc/", 6) == 0 || strncmp(path, "/sys/", 5) == 0)
    return "";
  return NULL;
}

/* =========================================================================
 * fake_sF-aware stdio wrappers
 * ========================================================================= */
FILE *hf_fopen(const char *p, const char *mode) {
  const char *synth = hf_synthetic_proc(p);
  if (synth) {
    size_t n = strlen(synth);
    if (n == 0) {
      return NULL;
    }
    return fmemopen((void *)synth, n, "r");
  }
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  if (mode && mode[0] == 'r' && strstr(m, "/UnityShaderCache/") != NULL) {
    errno = ENOENT;
    return NULL;
  }
  if (g_hf_cfg.log_jni && p && strstr(p, "pyvenv.cfg")) g_hf_py_trace = 1;
  u64 fo_t0 = armGetSystemTick();
  FILE *fp = fopen(m, mode);
  __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - fo_t0, __ATOMIC_RELAXED);
  __atomic_add_fetch(&g_io_opens, 1, __ATOMIC_RELAXED);
  if (!fp && errno == ENOENT && mode && (strchr(mode, 'w') || strchr(mode, 'a'))) {
    bh3_mkdir_parents(m);
    fp = fopen(m, mode);
  }
  if (!fp && mode && mode[0] == 'r') {
    char res_alt[640];
    if (bh3_try_resources_fallback(m, res_alt, sizeof(res_alt))) {
      fp = fopen(res_alt, mode);
      if (fp) {
        static int s_ffrb = 0;
        if (s_ffrb++ < 25) hf_log_printf("[io/RES-FB] fopen(%s) -> %s\n", p ? p : "?", res_alt);
      }
    }
    if (!fp && apkfs_ready()) {
      char arel[512];
      if (apkfs_extract_asset_rel(p, arel, sizeof(arel))) {
        fp = apkfs_fopen(arel);
        if (fp) {
          static int s_fapk = 0;
          if (s_fapk++ < 25) hf_log_printf("[apkfs] fopen(%s -> %s)\n", p ? p : "?", arel);
          return fp;
        }
      }
    }
  }
  if (fp) {
    int ffd = fileno(fp);
    int is_wr = (mode && (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+'))) ? 1 : 0;
    if (ffd >= 0) {
      if (ffd < 1024) g_bh3_fd_ino[ffd] = bh3_fnv1a64(m);
      if (is_wr) {
        mutexLock(&g_pread_lock);
        vfd_evict_path_locked(bh3_fnv1a64(m), neg_stat_hash2(m));
        pcache_invalidate_path_locked(bh3_fnv1a64(m));
        mutexUnlock(&g_pread_lock);
        bh3_wfd_register(ffd, m);
      }
    }
    if (mode && mode[0] == 'w' && strchr(mode, '+') == NULL) {
      setvbuf(fp, NULL, _IOFBF, 131072);
    } else if (ffd >= 0 && ffd < 1024 && mode &&
               mode[0] == 'r' && !strchr(mode, '+') && !strchr(mode, 'w') && !strchr(mode, 'a')) {
      struct hf_bionic_stat pst;
      int64_t fsz = 0;
      int ok = 0;
      if (pos_stat_lookup(m, &pst) && S_ISREG(pst.st_mode)) {
        fsz = (int64_t)pst.st_size;
        ok = 1;
      } else {
        struct stat rst;
        u64 st_t0 = armGetSystemTick();
        if (fstat(ffd, &rst) == 0 && S_ISREG(rst.st_mode)) {
          fsz = (int64_t)rst.st_size;
          ok = 1;
        }
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - st_t0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_io_stats, 1, __ATOMIC_RELAXED);
      }
      if (ok) {
        setvbuf(fp, NULL, _IONBF, 0);
        mutexLock(&g_pread_lock);
        ro_file_attach_locked(fp, ffd, fsz);
        mutexUnlock(&g_pread_lock);
      }
    }
  }
  if (fp && mode && (strchr(mode, 'w') || strchr(mode, 'a'))) neg_stat_invalidate_all();
  if (!fp && (errno == EMFILE || errno == ENFILE || errno == ENOMEM)) {
    hf_log_printf("[io/ERR-LIMIT] fopen(%s) FAILED errno=%d\n", m, errno);
  }
  if (g_hf_py_trace && g_py_trace_left > 0) {
    g_py_trace_left--;
    hf_log_printf("[py] fopen(%s, %s) -> %p\n", m, mode ? mode : "?", (void *)fp);
  } else if (!fp) {
    static int s_fmiss = 0;
    if (s_fmiss++ < 40) hf_log_printf("[io/MISS] fopen(%s, %s) -> NULL\n", m, mode ? mode : "?");
  } else {
    static int s_fhit = 0;
    if (s_fhit++ < 25) hf_log_printf("[io/OK] fopen(%s, %s)\n", m, mode ? mode : "?");
  }
  return fp;
}

FILE *fopen_fake(const char *path, const char *mode) {
  return hf_fopen(path, mode);
}

FILE *hf_freopen(const char *p, const char *mode, FILE *fp) {
  char m[640];
  hf_translate_path(p, m, sizeof(m));
  if (is_fake_file(fp)) {
    FILE *r = fopen(m, mode);
    if (r) {
      int nfd = fileno(r);
      if (nfd >= 0) pcache_invalidate_fd_tagged(nfd, "freopen-fake");
    }
    return r;
  }
  if (fp) {
    mutexLock(&g_pread_lock);
    ro_file_detach_locked(fp, 1);
    mutexUnlock(&g_pread_lock);
    int ofd = fileno(fp);
    if (ofd >= 0) pcache_invalidate_fd_tagged(ofd, "freopen-old");
  }
  FILE *r = freopen(m, mode, fp);
  if (r) {
    int nfd = fileno(r);
    if (nfd >= 0) pcache_invalidate_fd_tagged(nfd, "freopen-new");
  }
  return r;
}

size_t hf_fwrite(const void *ptr, size_t size, size_t n, FILE *f) {
  if (is_fake_file(f)) {
    char buf[512];
    size_t tot = size * n;
    if (tot >= sizeof(buf)) tot = sizeof(buf) - 1;
    memcpy(buf, ptr, tot);
    buf[tot] = '\0';
    hf_log_printf("[stdio] %s%s", buf, (tot > 0 && buf[tot - 1] == '\n') ? "" : "\n");
    return n;
  }
  return fwrite(ptr, size, n, f);
}

static uint64_t g_bh3_io_reads = 0;
static uint64_t g_bh3_io_bytes = 0;

void hf_io_get_stats(uint64_t *reads, uint64_t *bytes) {
  if (reads) *reads = __atomic_load_n(&g_bh3_io_reads, __ATOMIC_RELAXED);
  if (bytes) *bytes = __atomic_load_n(&g_bh3_io_bytes, __ATOMIC_RELAXED);
}

size_t hf_fread(void *ptr, size_t size, size_t n, FILE *f) {
  if (!f || is_fake_file(f)) return 0;
  if (size == 0 || n == 0) return 0;
  mutexLock(&g_pread_lock);
  HfRoFile *rf = ro_file_find_locked(f);
  if (rf) {
    size_t want = size * n;
    int saved_err = 0;
    ssize_t got;
    uint64_t ph = (rf->fd >= 0 && rf->fd < 1024) ? g_bh3_fd_ino[rf->fd] : 0;
    if (want <= HF_PCACHE_MAX_READ) {
      got = pcache_read_locked(rf->fd, ph, ptr, want, rf->pos, 1, &saved_err);
      if (got == -2) {
        errno = 0;
        u64 rd_t0 = armGetSystemTick();
        off_t sk = lseek(rf->fd, (off_t)rf->pos, SEEK_SET);
        got = (sk == (off_t)-1) ? -1 : read_full_locked(rf->fd, ptr, want);
        saved_err = errno;
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
        if (got > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)got, __ATOMIC_RELAXED);
      }
    } else {
      errno = 0;
      u64 rd_t0 = armGetSystemTick();
      off_t sk = lseek(rf->fd, (off_t)rf->pos, SEEK_SET);
      got = (sk == (off_t)-1) ? -1 : read_full_locked(rf->fd, ptr, want);
      saved_err = errno;
      __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
      if (got > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)got, __ATOMIC_RELAXED);
    }
    if (got > 0) {
      rf->pos += (int64_t)got;
      if ((size_t)got < want && saved_err == 0) rf->eof = 1;
      mutexUnlock(&g_pread_lock);
      __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)got, __ATOMIC_RELAXED);
      return (size_t)got / size;
    }
    if (got == 0) {
      rf->eof = 1;
      mutexUnlock(&g_pread_lock);
      return 0;
    }
    rf->err = 1;
    mutexUnlock(&g_pread_lock);
    errno = saved_err;
    return 0;
  }
  mutexUnlock(&g_pread_lock);
  u64 rd_t0 = armGetSystemTick();
  size_t r = fread(ptr, size, n, f);
  __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
  if (r > 0) {
    __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)(r * size), __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)(r * size), __ATOMIC_RELAXED);
  }
  return r;
}

int hf_fputc(int c, FILE *f) {
  if (is_fake_file(f)) return c;
  return fputc(c, f);
}

int hf_fputs(const char *s, FILE *f) {
  if (is_fake_file(f)) {
    if (s) hf_log_printf("[stdio] %s%s", s, (s[0] && s[strlen(s) - 1] == '\n') ? "" : "\n");
    return 0;
  }
  return fputs(s, f);
}

int hf_fflush(FILE *f) {
  if (!f || is_fake_file(f)) return 0;
  return fflush(f);
}

int hf_fclose(FILE *f) {
  if (!f || is_fake_file(f)) return 0;
  mutexLock(&g_pread_lock);
  ro_file_detach_locked(f, 0);
  mutexUnlock(&g_pread_lock);
  int ffd = fileno(f);
  int was_wr = 0;
  if (ffd >= 0) {
    for (int i = 0; i < BH3_MAX_WFD; i++) {
      if (g_bh3_wfd[i].path[0] && g_bh3_wfd[i].fd == ffd) { was_wr = 1; break; }
    }
    bh3_wfd_unregister(ffd);
    if (was_wr) pcache_invalidate_fd_tagged(ffd, "fclose-wr");
  }
  int rc = fclose(f);
  if (was_wr) neg_stat_invalidate_all();
  return rc;
}

int fclose_fake(FILE *fp) {
  return hf_fclose(fp);
}

int hf_fprintf(FILE *f, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = hf_vfprintf(f, fmt, ap);
  va_end(ap);
  return r;
}

int hf_vfprintf(FILE *f, const char *fmt, va_list ap) {
  if (is_fake_file(f)) {
    char buf[512];
    int r = vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    if (r > 0) {
      size_t n = (size_t)r < sizeof(buf) ? (size_t)r : sizeof(buf) - 1;
      hf_log_printf("[stdio] %s%s", buf, (n > 0 && buf[n - 1] == '\n') ? "" : "\n");
    }
    return r;
  }
  return vfprintf(f, fmt, ap);
}

int hf_getc(FILE *f) {
  if (!f || is_fake_file(f)) return EOF;
  unsigned char ch = 0;
  mutexLock(&g_pread_lock);
  int tracked = (ro_file_find_locked(f) != NULL);
  mutexUnlock(&g_pread_lock);
  if (tracked) return (hf_fread(&ch, 1, 1, f) == 1) ? (int)ch : EOF;
  return getc(f);
}
int hf_fgetc(FILE *f) {
  return hf_getc(f);
}
char *hf_fgets(char *s, int n, FILE *f) {
  if (!f || is_fake_file(f)) return NULL;
  mutexLock(&g_pread_lock);
  ro_file_detach_locked(f, 1);
  mutexUnlock(&g_pread_lock);
  return fgets(s, n, f);
}
char *hf_fgets_chk(char *s, int n, FILE *f, size_t ss) { (void)ss; return hf_fgets(s, n, f); }
int hf_ungetc(int c, FILE *f) {
  if (!f || is_fake_file(f)) return EOF;
  mutexLock(&g_pread_lock);
  ro_file_detach_locked(f, 1);
  mutexUnlock(&g_pread_lock);
  return ungetc(c, f);
}
int hf_ferror(FILE *f) {
  if (!f || is_fake_file(f)) return 0;
  mutexLock(&g_pread_lock);
  HfRoFile *rf = ro_file_find_locked(f);
  if (rf) { int e = rf->err; mutexUnlock(&g_pread_lock); return e; }
  mutexUnlock(&g_pread_lock);
  return ferror(f);
}
int hf_feof(FILE *f) {
  if (!f || is_fake_file(f)) return 1;
  mutexLock(&g_pread_lock);
  HfRoFile *rf = ro_file_find_locked(f);
  if (rf) { int e = rf->eof; mutexUnlock(&g_pread_lock); return e; }
  mutexUnlock(&g_pread_lock);
  return feof(f);
}
void hf_clearerr(FILE *f) {
  if (!f || is_fake_file(f)) return;
  mutexLock(&g_pread_lock);
  HfRoFile *rf = ro_file_find_locked(f);
  if (rf) { rf->eof = 0; rf->err = 0; mutexUnlock(&g_pread_lock); return; }
  mutexUnlock(&g_pread_lock);
  clearerr(f);
}
int hf_fileno(FILE *f) {
  if (!f) { errno = EBADF; return -1; }
  if (is_fake_file(f))
    return (int)(((const uint8_t *)f - &hf_bionic_sF[0][0]) / 0x100);
  return fileno(f);
}
int hf_fseeko(FILE *f, off_t off, int whence) {
  if (!f || is_fake_file(f)) return -1;
  mutexLock(&g_pread_lock);
  HfRoFile *rf = ro_file_find_locked(f);
  if (rf) {
    int64_t base = (whence == SEEK_SET) ? 0
                 : (whence == SEEK_CUR) ? rf->pos
                 : (whence == SEEK_END) ? rf->size
                 : -1;
    if (base < 0) {
      rf->err = 1;
      mutexUnlock(&g_pread_lock);
      errno = EINVAL;
      return -1;
    }
    int64_t np = base + (int64_t)off;
    if (np < 0) {
      rf->err = 1;
      mutexUnlock(&g_pread_lock);
      errno = EINVAL;
      return -1;
    }
    rf->pos = np;
    rf->eof = 0;
    mutexUnlock(&g_pread_lock);
    return 0;
  }
  mutexUnlock(&g_pread_lock);
  return fseeko(f, off, whence);
}
int hf_fseek(FILE *f, long off, int whence) {
  return hf_fseeko(f, (off_t)off, whence);
}
off_t hf_ftello(FILE *f) {
  if (!f || is_fake_file(f)) return (off_t)-1;
  mutexLock(&g_pread_lock);
  HfRoFile *rf = ro_file_find_locked(f);
  if (rf) {
    off_t p = (off_t)rf->pos;
    mutexUnlock(&g_pread_lock);
    return p;
  }
  mutexUnlock(&g_pread_lock);
  return ftello(f);
}
long hf_ftell(FILE *f) {
  return (long)hf_ftello(f);
}
void hf_setbuf(FILE *f, char *buf) { if (!is_fake_file(f)) setbuf(f, buf); }
int hf_setvbuf(FILE *f, char *buf, int mode, size_t size) {
  return is_fake_file(f) ? 0 : setvbuf(f, buf, mode, size);
}

/* =========================================================================
 * Bionic pthread_* & sem_* wrappers (thread-safe lazy init)
 * ========================================================================= */
static Mutex g_bionic_init_lock;

static inline void bionic_init_lock(void) { mutexLock(&g_bionic_init_lock); }
static inline void bionic_init_unlock(void) { mutexUnlock(&g_bionic_init_lock); }

/* Android Bionic AArch64 pthread_mutex_t (40B), pthread_cond_t (48B),
 * pthread_rwlock_t (56B), and sem_t (16B) only guarantee 4-byte alignment.
 * ARMv8 64-bit ldar/stlr ALWAYS trap (ESR=0x92000021) if not 8-byte aligned
 * on real Tegra X1 hardware. Round up to the first 8-byte-aligned slot inside
 * the struct (max span [7..14] <= 16 bytes for every alignment mod 8). */
static inline uintptr_t *hf_bionic_slot(void *p) {
  return (uintptr_t *)(((uintptr_t)p + 7u) & ~(uintptr_t)7u);
}

static inline uint32_t hf_bionic_init_word(const void *p) {
  uint32_t w = 0;
  memcpy(&w, p, sizeof(w));
  return w;
}

int hf_pthread_mutexattr_init(int *attr) { if (attr) *attr = 0; return 0; }
int hf_pthread_mutexattr_destroy(int *attr) { (void)attr; return 0; }
int hf_pthread_mutexattr_settype(int *attr, int type) { if (attr) *attr = type; return 0; }

int hf_pthread_mutex_init(pthread_mutex_t **uid, const int *attr) {
  if (!uid) return EINVAL;
  pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof(pthread_mutex_t));
  if (!m) return ENOMEM;
  int recursive = (attr && *attr == 1); /* Bionic PTHREAD_MUTEX_RECURSIVE == 1 */
  int ret;
  if (recursive) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    ret = pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
  } else {
    ret = pthread_mutex_init(m, NULL);
  }
  if (ret != 0) {
    free(m);
    return ret;
  }
  __atomic_store_n(hf_bionic_slot(uid), (uintptr_t)m, __ATOMIC_RELEASE);
  return 0;
}

int hf_pthread_mutex_destroy(pthread_mutex_t **uid) {
  if (!uid) return 0;
  uintptr_t *slot = hf_bionic_slot(uid);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) {
    pthread_mutex_destroy((pthread_mutex_t *)cur);
    free((void *)cur);
    __atomic_store_n(slot, 0, __ATOMIC_RELEASE);
  }
  uint32_t z = 0;
  memcpy(uid, &z, sizeof(z));
  return 0;
}

static pthread_mutex_t *ensure_mutex(pthread_mutex_t **uid) {
  if (!uid) return NULL;
  uintptr_t *slot = hf_bionic_slot(uid);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) return (pthread_mutex_t *)cur;
  bionic_init_lock();
  cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur < 0x10000u) {
    int recursive = (hf_bionic_init_word(uid) == 0x4000u);
    int attr = 1;
    if (hf_pthread_mutex_init(uid, recursive ? &attr : NULL) == 0)
      cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    else
      cur = 0;
  }
  bionic_init_unlock();
  return (cur >= 0x10000u) ? (pthread_mutex_t *)cur : NULL;
}

int hf_pthread_mutex_lock(pthread_mutex_t **uid) {
  pthread_mutex_t *m = ensure_mutex(uid);
  if (!m) return EINVAL;
  int tr = pthread_mutex_trylock(m);
  if (tr == 0) return 0;
  if (tr != EBUSY) return tr;
  if (g_hf_py_trace) {
    void *ra = __builtin_return_address(0);
    HfThrWaitSlot *s = thr_wait_slot();
    thr_wait_enter(s, "mutex_lock", (void *)uid, ra);
    HfGcParkFrame pf;
    HF_GC_PARK_ENTER(pf);
    for (int i = 0; i < 500; i++) {
      svcSleepThread(1000000ULL);
      tr = pthread_mutex_trylock(m);
      if (tr == 0) {
        HF_GC_PARK_EXIT_MTX(pf, m);
        thr_wait_leave(s);
        return 0;
      }
      if (tr != EBUSY) break;
    }
    if (tr == EBUSY && __sync_fetch_and_add(&g_lock_stall_log_cnt, 1) < 20) {
      hf_log_printf("[LOCK-STALL] mutex_lock mtx=%p ra=%p (libUE4+0x%lx) tid=0x%lx\n",
                    (void *)uid, ra, (unsigned long)thr_ue4_off(ra),
                    (unsigned long)pthread_self());
    }
    int rc = pthread_mutex_lock(m);
    HF_GC_PARK_EXIT_MTX(pf, (rc == 0) ? m : NULL);
    thr_wait_leave(s);
    return rc;
  }
  HfGcParkFrame pf;
  HF_GC_PARK_ENTER(pf);
  int rc = pthread_mutex_lock(m);
  HF_GC_PARK_EXIT_MTX(pf, (rc == 0) ? m : NULL);
  return rc;
}

int hf_pthread_mutex_trylock(pthread_mutex_t **uid) {
  pthread_mutex_t *m = ensure_mutex(uid);
  if (!m) return EINVAL;
  return pthread_mutex_trylock(m);
}

int hf_pthread_mutex_unlock(pthread_mutex_t **uid) {
  pthread_mutex_t *m = ensure_mutex(uid);
  if (!m) return EINVAL;
  return pthread_mutex_unlock(m);
}

int hf_pthread_mutex_timedlock(pthread_mutex_t **uid, const struct timespec *abs) {
  (void)abs;
  pthread_mutex_t *m = ensure_mutex(uid);
  if (!m) return EINVAL;
  for (int i = 0; i < 1000; i++) {
    if (pthread_mutex_trylock(m) == 0) return 0;
    svcSleepThread(1000000ULL);
  }
  return BIONIC_ETIMEDOUT;
}

int hf_pthread_condattr_init(int *attr) { if (attr) *attr = 0; return 0; }
int hf_pthread_condattr_destroy(int *attr) { (void)attr; return 0; }

int hf_pthread_cond_init(pthread_cond_t **cnd, const int *attr) {
  (void)attr;
  if (!cnd) return EINVAL;
  pthread_cond_t *c = (pthread_cond_t *)calloc(1, sizeof(pthread_cond_t));
  if (!c) return ENOMEM;
  int ret = pthread_cond_init(c, NULL);
  if (ret != 0) {
    free(c);
    return ret;
  }
  __atomic_store_n(hf_bionic_slot(cnd), (uintptr_t)c, __ATOMIC_RELEASE);
  return 0;
}

int hf_pthread_cond_destroy(pthread_cond_t **cnd) {
  if (!cnd) return 0;
  uintptr_t *slot = hf_bionic_slot(cnd);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) {
    pthread_cond_destroy((pthread_cond_t *)cur);
    free((void *)cur);
    __atomic_store_n(slot, 0, __ATOMIC_RELEASE);
  }
  return 0;
}

static pthread_cond_t *ensure_cond(pthread_cond_t **cnd) {
  if (!cnd) return NULL;
  uintptr_t *slot = hf_bionic_slot(cnd);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) return (pthread_cond_t *)cur;
  bionic_init_lock();
  cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur < 0x10000u) {
    if (hf_pthread_cond_init(cnd, NULL) == 0)
      cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    else
      cur = 0;
  }
  bionic_init_unlock();
  return (cur >= 0x10000u) ? (pthread_cond_t *)cur : NULL;
}

int hf_pthread_cond_broadcast(pthread_cond_t **cnd) {
  pthread_cond_t *c = ensure_cond(cnd);
  if (!c) return EINVAL;
  return pthread_cond_broadcast(c);
}

int hf_pthread_cond_signal(pthread_cond_t **cnd) {
  pthread_cond_t *c = ensure_cond(cnd);
  if (!c) return EINVAL;
  return pthread_cond_signal(c);
}

#define HF_COND_WAIT_CAP_MS      250
#define HF_COND_TIMEDWAIT_CAP_MS 100

int hf_pthread_cond_wait(pthread_cond_t **cnd, pthread_mutex_t **mtx) {
  pthread_cond_t *c = ensure_cond(cnd);
  if (!c) return EINVAL;
  pthread_mutex_t *m = ensure_mutex(mtx);
  if (!m) return EINVAL;
  struct timespec cap;
  clock_gettime(CLOCK_REALTIME, &cap);
  long add = HF_COND_WAIT_CAP_MS * 1000000L;
  cap.tv_sec += (cap.tv_nsec + add) / 1000000000L;
  cap.tv_nsec = (cap.tv_nsec + add) % 1000000000L;
  void *ra = __builtin_return_address(0);
  py_wait_probe("cond_w", ra, HF_COND_WAIT_CAP_MS);
  HfThrWaitSlot *s = g_hf_cfg.debug ? thr_wait_slot() : NULL;
  thr_wait_enter(s, "cond_w", (void *)cnd, ra);
  HfGcParkFrame pf;
  HF_GC_PARK_ENTER(pf);
  int r = pthread_cond_timedwait(c, m, &cap);
  HF_GC_PARK_EXIT_MTX(pf, m);
  thr_wait_leave(s);
  return (r == ETIMEDOUT) ? 0 : r;
}

int hf_pthread_cond_timedwait(pthread_cond_t **cnd, pthread_mutex_t **mtx,
                              const struct timespec *t) {
  pthread_cond_t *c = ensure_cond(cnd);
  if (!c) return EINVAL;
  pthread_mutex_t *m = ensure_mutex(mtx);
  if (!m) return EINVAL;
  struct timespec now_rt, now_mono;
  clock_gettime(CLOCK_REALTIME, &now_rt);
  clock_gettime(CLOCK_MONOTONIC, &now_mono);
  int64_t cap_ns = (int64_t)HF_COND_TIMEDWAIT_CAP_MS * 1000000LL;
  int64_t rem_ns = cap_ns;
  int capped = 0;
  if (t) {
    const struct timespec *ref = (t->tv_sec >= 1000000000L) ? &now_rt : &now_mono;
    rem_ns = (int64_t)(t->tv_sec - ref->tv_sec) * 1000000000LL +
             (int64_t)(t->tv_nsec - ref->tv_nsec);
    if (rem_ns < 0) rem_ns = 0;
    if (rem_ns > cap_ns) { rem_ns = cap_ns; capped = 1; }
  }
  void *ra = __builtin_return_address(0);
  py_wait_probe("cond_tw", ra, (long)(rem_ns / 1000000LL));
  struct timespec use = now_rt;
  int64_t tot_ns = (int64_t)use.tv_nsec + rem_ns;
  use.tv_sec += (time_t)(tot_ns / 1000000000LL);
  use.tv_nsec = (long)(tot_ns % 1000000000LL);
  HfThrWaitSlot *s = g_hf_cfg.debug ? thr_wait_slot() : NULL;
  thr_wait_enter(s, "cond_tw", (void *)cnd, ra);
  HfGcParkFrame pf;
  HF_GC_PARK_ENTER(pf);
  int r = pthread_cond_timedwait(c, m, &use);
  HF_GC_PARK_EXIT_MTX(pf, m);
  thr_wait_leave(s);
  if (r == ETIMEDOUT) return capped ? 0 : BIONIC_ETIMEDOUT;
  return r;
}

typedef struct { RwLock lock; } HfRwLock;

static HfRwLock *ensure_rwlock(void **storage) {
  if (!storage) return NULL;
  uintptr_t *slot = hf_bionic_slot(storage);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) return (HfRwLock *)cur;
  bionic_init_lock();
  cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur < 0x10000u) {
    HfRwLock *l = (HfRwLock *)calloc(1, sizeof(HfRwLock));
    if (l) rwlockInit(&l->lock);
    __atomic_store_n(slot, (uintptr_t)l, __ATOMIC_RELEASE);
    cur = (uintptr_t)l;
  }
  bionic_init_unlock();
  return (HfRwLock *)cur;
}

int hf_pthread_rwlock_init(void **rw, const void *attr) {
  (void)attr;
  if (!rw) return EINVAL;
  HfRwLock *l = (HfRwLock *)calloc(1, sizeof(HfRwLock));
  if (!l) return ENOMEM;
  rwlockInit(&l->lock);
  __atomic_store_n(hf_bionic_slot(rw), (uintptr_t)l, __ATOMIC_RELEASE);
  return 0;
}

int hf_pthread_rwlock_destroy(void **rw) {
  if (!rw) return 0;
  uintptr_t *slot = hf_bionic_slot(rw);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) {
    free((void *)cur);
    __atomic_store_n(slot, 0, __ATOMIC_RELEASE);
  }
  return 0;
}

int hf_pthread_rwlock_rdlock(void **rw) {
  HfRwLock *l = ensure_rwlock(rw);
  if (!l) return ENOMEM;
  if (g_hf_py_trace && !rwlockTryReadLock(&l->lock)) {
    void *ra = __builtin_return_address(0);
    HfThrWaitSlot *s = thr_wait_slot();
    thr_wait_enter(s, "rwlock_rd", (void *)rw, ra);
    int got = 0;
    for (int i = 0; i < 500; i++) {
      svcSleepThread(1000000ULL);
      if (rwlockTryReadLock(&l->lock)) { got = 1; break; }
    }
    if (!got) {
      if (__sync_fetch_and_add(&g_lock_stall_log_cnt, 1) < 20) {
        hf_log_printf("[LOCK-STALL] rwlock_rd rw=%p ra=%p (libUE4+0x%lx) tid=0x%lx\n",
                      (void *)rw, ra, (unsigned long)thr_ue4_off(ra),
                      (unsigned long)pthread_self());
      }
      rwlockReadLock(&l->lock);
    }
    thr_wait_leave(s);
    return 0;
  }
  if (!g_hf_py_trace) rwlockReadLock(&l->lock);
  return 0;
}

int hf_pthread_rwlock_tryrdlock(void **rw) {
  HfRwLock *l = ensure_rwlock(rw);
  if (!l) return ENOMEM;
  return rwlockTryReadLock(&l->lock) ? 0 : EBUSY;
}

int hf_pthread_rwlock_wrlock(void **rw) {
  HfRwLock *l = ensure_rwlock(rw);
  if (!l) return ENOMEM;
  if (g_hf_py_trace && !rwlockTryWriteLock(&l->lock)) {
    void *ra = __builtin_return_address(0);
    HfThrWaitSlot *s = thr_wait_slot();
    thr_wait_enter(s, "rwlock_wr", (void *)rw, ra);
    int got = 0;
    for (int i = 0; i < 500; i++) {
      svcSleepThread(1000000ULL);
      if (rwlockTryWriteLock(&l->lock)) { got = 1; break; }
    }
    if (!got) {
      if (__sync_fetch_and_add(&g_lock_stall_log_cnt, 1) < 20) {
        hf_log_printf("[LOCK-STALL] rwlock_wr rw=%p ra=%p (libUE4+0x%lx) tid=0x%lx\n",
                      (void *)rw, ra, (unsigned long)thr_ue4_off(ra),
                      (unsigned long)pthread_self());
      }
      rwlockWriteLock(&l->lock);
    }
    thr_wait_leave(s);
    return 0;
  }
  if (!g_hf_py_trace) rwlockWriteLock(&l->lock);
  return 0;
}

int hf_pthread_rwlock_unlock(void **rw) {
  HfRwLock *l = ensure_rwlock(rw);
  if (!l) return EINVAL;
  if (rwlockIsWriteLockHeldByCurrentThread(&l->lock))
    rwlockWriteUnlock(&l->lock);
  else
    rwlockReadUnlock(&l->lock);
  return 0;
}

int hf_pthread_once(volatile int *once, void (*init)(void)) {
  if (!once || !init) return EINVAL;
  int st = __atomic_load_n(once, __ATOMIC_ACQUIRE);
  if (st == 2) return 0;
  int expected = 0;
  if (__atomic_compare_exchange_n(once, &expected, 1, 0,
                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    (*init)();
    __atomic_store_n(once, 2, __ATOMIC_RELEASE);
    return 0;
  }
  while (__atomic_load_n(once, __ATOMIC_ACQUIRE) == 1)
    svcSleepThread(100000ULL);
  return 0;
}

#define HF_ATTR_MAGIC 0x41545452u /* 'ATTR' */
typedef struct {
  uint32_t magic;
  uint32_t detach;
  size_t   stacksize;
} HfBionicAttr;

int hf_pthread_attr_init(void *attr) {
  if (attr) {
    HfBionicAttr *o = (HfBionicAttr *)attr;
    o->magic = HF_ATTR_MAGIC;
    o->detach = 0;
    o->stacksize = 0;
  }
  return 0;
}

int hf_pthread_attr_destroy(void *attr) { (void)attr; return 0; }

int hf_pthread_attr_setdetachstate(void *attr, int state) {
  if (attr) {
    HfBionicAttr *o = (HfBionicAttr *)attr;
    if (o->magic == HF_ATTR_MAGIC) o->detach = (uint32_t)state;
  }
  return 0;
}

int hf_pthread_attr_setstacksize(void *attr, size_t stacksize) {
  if (attr) {
    HfBionicAttr *o = (HfBionicAttr *)attr;
    if (o->magic == HF_ATTR_MAGIC) o->stacksize = stacksize;
  }
  return 0;
}

int hf_pthread_attr_getstacksize(const void *attr, size_t *stacksize) {
  if (stacksize) {
    const HfBionicAttr *o = (const HfBionicAttr *)attr;
    *stacksize = (attr && o->magic == HF_ATTR_MAGIC && o->stacksize)
                     ? o->stacksize
                     : (512u * 1024u);
  }
  return 0;
}

int hf_pthread_attr_setschedparam(void *attr, const void *param) {
  (void)attr; (void)param;
  return 0;
}

typedef struct {
  void *(*entry)(void *);
  void *arg;
  int   seq;
  uint8_t tls[HF_BIONIC_TLS_SIZE] __attribute__((aligned(16)));
} HfThreadStart;

static void *hf_thread_trampoline(void *p) {
  HfThreadStart *ts = (HfThreadStart *)p;
  hf_install_bionic_tls(ts->tls);
  hf_gc_register_thread(pthread_self());
  s32 core = 1 + (ts->seq & 1);
  Thread *self = threadGetSelf();
  if (self) {
    svcSetThreadCoreMask(self->handle, core, 0x7u);
  }
  if (ts->seq < 12) {
    hf_log_printf("[thr] tid #%d -> core %d (mask=0x7)\n", ts->seq, (int)core);
  }
  void *ret = ts->entry(ts->arg);
  hf_gc_unregister_thread(pthread_self());
  return ret;
}

int hf_pthread_create(pthread_t *thread, const void *bionic_attr,
                      void *(*entry)(void *), void *arg) {
  if (!thread || !entry) return EINVAL;
  HfThreadStart *ts = (HfThreadStart *)memalign(16, sizeof(HfThreadStart));
  if (!ts) return ENOMEM;
  memset(ts, 0, sizeof(*ts));
  ts->entry = entry;
  ts->arg = arg;

  size_t stack = 0;
  int detached = 0;
  if (bionic_attr) {
    const HfBionicAttr *o = (const HfBionicAttr *)bionic_attr;
    if (o->magic == HF_ATTR_MAGIC) {
      stack = o->stacksize;
      detached = (o->detach == 1);
    }
  }
  static int s_thread_seq = 0;
  int seq = s_thread_seq++;
  ts->seq = seq;
  size_t min_stack = (seq == 0) ? (4096u << 10) : (1024u << 10);
  if (stack < min_stack) stack = min_stack;
  stack = (stack + 0xFFFu) & ~(size_t)0xFFFu;
  if (seq < 8) {
    hf_log_printf("[thr] pthread_create #%d stack=%zu KB\n", seq, stack >> 10);
  }
  if (g_hf_py_trace) {
    static int s_py_thr_cnt = 0;
    if (s_py_thr_cnt++ < 20) {
      hf_log_printf("[thr/py] pthread_create #%d entry=%p (libUE4+0x%lx) stack=%zu KB\n",
                    seq, (void *)entry, (unsigned long)thr_ue4_off((void *)entry), stack >> 10);
    }
  }

  pthread_attr_t na;
  pthread_attr_init(&na);
  pthread_attr_setstacksize(&na, stack);
  if (detached)
    pthread_attr_setdetachstate(&na, PTHREAD_CREATE_DETACHED);
  int rc = pthread_create(thread, &na, hf_thread_trampoline, ts);
  pthread_attr_destroy(&na);
  if (rc != 0) {
    free(ts);
    return rc;
  }
  return 0;
}

int hf_pthread_join(pthread_t thread, void **retval) {
  void *ra = __builtin_return_address(0);
  if (g_hf_py_trace) {
    py_wait_probe("pthread_join", ra, (long)(uintptr_t)thread);
    HfThrWaitSlot *s = thr_wait_slot();
    thr_wait_enter(s, "pthread_join", (void *)(uintptr_t)thread, ra);
    int r = pthread_join(thread, retval);
    thr_wait_leave(s);
    return r;
  }
  return pthread_join(thread, retval);
}

/* =========================================================================
 * Bionic pthread_key_* emulator (128 keys over 1 libnx master TLS key)
 * Horizon OS libnx only has 12 threadTlsAlloc slots; UE4.25 + CPython +
 * Wwise allocate many more. Pattern adapted from BanhMi93P/megabonk-nx.
 * ========================================================================= */
#define HF_FAKE_KEYS_MAX 128
static Mutex g_key_mtx;
static struct { int used; void (*dtor)(void *); } g_key_table[HF_FAKE_KEYS_MAX];
static pthread_key_t g_master_key;
static int g_master_key_ready = 0;
typedef struct { void *values[HF_FAKE_KEYS_MAX]; } HfKeyValues;

static void hf_master_key_dtor(void *p) {
  HfKeyValues *kv = (HfKeyValues *)p;
  for (int iter = 0; iter < 4; iter++) {
    int again = 0;
    for (int i = 0; i < HF_FAKE_KEYS_MAX; i++) {
      void *v = kv->values[i];
      if (g_key_table[i].used && g_key_table[i].dtor && v) {
        kv->values[i] = NULL;
        g_key_table[i].dtor(v);
        again = 1;
      }
    }
    if (!again) break;
  }
  free(kv);
}

int hf_pthread_key_create(unsigned *key, void (*dtor)(void *)) {
  if (!key) return EINVAL;
  mutexLock(&g_key_mtx);
  if (!g_master_key_ready) {
    if (pthread_key_create(&g_master_key, hf_master_key_dtor) != 0) {
      mutexUnlock(&g_key_mtx);
      hf_log_printf("[tls/ERR] hf_pthread_key_create: master key alloc failed!\n");
      return EAGAIN;
    }
    g_master_key_ready = 1;
  }
  for (unsigned i = 0; i < HF_FAKE_KEYS_MAX; i++) {
    if (!g_key_table[i].used) {
      g_key_table[i].used = 1;
      g_key_table[i].dtor = dtor;
      *key = i + 1; /* 1-based so 0 means unset */
      mutexUnlock(&g_key_mtx);
      return 0;
    }
  }
  mutexUnlock(&g_key_mtx);
  hf_log_printf("[tls/ERR] hf_pthread_key_create: out of %d keys!\n", HF_FAKE_KEYS_MAX);
  return EAGAIN;
}

int hf_pthread_key_delete(unsigned key) {
  if (key == 0 || key > HF_FAKE_KEYS_MAX) return EINVAL;
  mutexLock(&g_key_mtx);
  g_key_table[key - 1].used = 0;
  g_key_table[key - 1].dtor = NULL;
  mutexUnlock(&g_key_mtx);
  return 0;
}

void *hf_pthread_getspecific(unsigned key) {
  if (key == 0 || key > HF_FAKE_KEYS_MAX || !g_master_key_ready) return NULL;
  HfKeyValues *kv = (HfKeyValues *)pthread_getspecific(g_master_key);
  return kv ? kv->values[key - 1] : NULL;
}

int hf_pthread_setspecific(unsigned key, const void *value) {
  if (key == 0 || key > HF_FAKE_KEYS_MAX || !g_master_key_ready) return EINVAL;
  HfKeyValues *kv = (HfKeyValues *)pthread_getspecific(g_master_key);
  if (!kv) {
    kv = (HfKeyValues *)calloc(1, sizeof(HfKeyValues));
    if (!kv) return ENOMEM;
    pthread_setspecific(g_master_key, kv);
  }
  kv->values[key - 1] = (void *)value;
  return 0;
}

typedef struct { Semaphore sem; } HfSem;

static inline HfSem *get_sem(void **s) {
  if (!s) return NULL;
  uintptr_t cur = __atomic_load_n(hf_bionic_slot(s), __ATOMIC_ACQUIRE);
  return (cur >= 0x10000u) ? (HfSem *)cur : NULL;
}

int hf_sem_init(void **s, int pshared, unsigned int value) {
  (void)pshared;
  if (!s) return -1;
  HfSem *fs = (HfSem *)calloc(1, sizeof(HfSem));
  if (!fs) { errno = ENOMEM; return -1; }
  semaphoreInit(&fs->sem, value);
  __atomic_store_n(hf_bionic_slot(s), (uintptr_t)fs, __ATOMIC_RELEASE);
  return 0;
}

int hf_sem_destroy(void **s) {
  if (!s) return 0;
  uintptr_t *slot = hf_bionic_slot(s);
  uintptr_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (cur >= 0x10000u) {
    free((void *)cur);
    __atomic_store_n(slot, 0, __ATOMIC_RELEASE);
  }
  return 0;
}

int hf_sem_post(void **s) {
  HfSem *fs = get_sem(s);
  if (fs) semaphoreSignal(&fs->sem);
  return 0;
}

int hf_sem_wait(void **s) {
  HfSem *fs = get_sem(s);
  if (fs) {
    if (semaphoreTryWait(&fs->sem)) return 0;
    if (g_hf_py_trace) {
      void *ra = __builtin_return_address(0);
      HfThrWaitSlot *sl = thr_wait_slot();
      thr_wait_enter(sl, "sem_wait", (void *)s, ra);
      HfGcParkFrame pf;
      HF_GC_PARK_ENTER(pf);
      int got = 0;
      for (int i = 0; i < 500; i++) {
        svcSleepThread(1000000ULL);
        if (semaphoreTryWait(&fs->sem)) { got = 1; break; }
      }
      if (!got) {
        if (__sync_fetch_and_add(&g_lock_stall_log_cnt, 1) < 20) {
          hf_log_printf("[LOCK-STALL] sem_wait sem=%p ra=%p (libUE4+0x%lx) tid=0x%lx\n",
                        (void *)s, ra, (unsigned long)thr_ue4_off(ra),
                        (unsigned long)pthread_self());
        }
        semaphoreWait(&fs->sem);
      }
      HF_GC_PARK_EXIT(pf);
      thr_wait_leave(sl);
      return 0;
    }
    HfGcParkFrame pf;
    HF_GC_PARK_ENTER(pf);
    semaphoreWait(&fs->sem);
    HF_GC_PARK_EXIT(pf);
  }
  return 0;
}

int hf_sem_trywait(void **s) {
  HfSem *fs = get_sem(s);
  if (fs && semaphoreTryWait(&fs->sem))
    return 0;
  errno = EAGAIN;
  return -1;
}

int hf_sem_timedwait(void **s, const struct timespec *abs) {
  if (hf_sem_trywait(s) == 0) return 0;
  void *ra = __builtin_return_address(0);
  py_wait_probe("sem_tw", ra, 0);
  HfThrWaitSlot *sl = g_hf_cfg.debug ? thr_wait_slot() : NULL;
  thr_wait_enter(sl, "sem_tw", (void *)s, ra);
  int rem_ms = 100;
  if (abs) {
    struct timespec now_rt, now_mono;
    clock_gettime(CLOCK_REALTIME, &now_rt);
    clock_gettime(CLOCK_MONOTONIC, &now_mono);
    const struct timespec *ref = (abs->tv_sec >= 1000000000L) ? &now_rt : &now_mono;
    int64_t rem_ns = (int64_t)(abs->tv_sec - ref->tv_sec) * 1000000000LL +
                     (int64_t)(abs->tv_nsec - ref->tv_nsec);
    rem_ms = (int)(rem_ns / 1000000LL);
    if (rem_ms < 0) rem_ms = 0;
    if (rem_ms > 1000) rem_ms = 1000;
  }
  HfGcParkFrame pf;
  HF_GC_PARK_ENTER(pf);
  for (int i = 0; i < rem_ms; i++) {
    svcSleepThread(1000000ULL);
    if (hf_sem_trywait(s) == 0) {
      HF_GC_PARK_EXIT(pf);
      thr_wait_leave(sl);
      return 0;
    }
  }
  HF_GC_PARK_EXIT(pf);
  thr_wait_leave(sl);
  errno = BIONIC_ETIMEDOUT;
  return -1;
}

int hf_sem_getvalue(void **s, int *val) {
  HfSem *fs = get_sem(s);
  if (val) *val = fs ? (int)fs->sem.count : 0;
  return 0;
}

/* =========================================================================
 * Bionic mmap / munmap / mprotect / madvise (page-granular tracking)
 * Supports sub-range munmap trimming without freeing live tails.
 * ========================================================================= */
#define BIONIC_PROT_NONE     0x0
#define BIONIC_PROT_EXEC     0x4
#define BIONIC_MAP_FIXED     0x10
#define BIONIC_MAP_ANONYMOUS 0x20
#define HF_MMAP_MAX_REGIONS  65536
#define HF_MMAP_HT_SIZE      65536u
#define HF_MMAP_HT_MASK      (HF_MMAP_HT_SIZE - 1u)
#define HF_MMAP_PAGE         4096u
#define HF_MMAP_4M_SLAB      (4u * 1024u * 1024u)
#define HF_MMAP_4M_CACHE_MAX 2

typedef struct {
  uintptr_t base;
  size_t    len;
  size_t    live_bytes;
  int32_t   next;
  int       in_use;
  int       is_4m_anon;
  int       is_file;
} HfMmapRegion;

static HfMmapRegion g_mmap_regions[HF_MMAP_MAX_REGIONS];
static int32_t      g_mmap_ht[HF_MMAP_HT_SIZE];
static int32_t      g_mmap_free_head = -1;
static int          g_mmap_ht_inited = 0;

static inline uint32_t mmap_hash(uintptr_t base) {
  return (uint32_t)(((base >> 12) * 2654435761u) & HF_MMAP_HT_MASK);
}

static void mmap_ht_init_locked(void) {
  if (g_mmap_ht_inited) return;
  for (uint32_t i = 0; i < HF_MMAP_HT_SIZE; i++) g_mmap_ht[i] = -1;
  for (int i = 0; i < HF_MMAP_MAX_REGIONS - 1; i++) g_mmap_regions[i].next = i + 1;
  g_mmap_regions[HF_MMAP_MAX_REGIONS - 1].next = -1;
  g_mmap_free_head = 0;
  g_mmap_ht_inited = 1;
}
static uint64_t     g_stat_mmap_anon_bytes = 0;
static uint64_t     g_stat_mmap_file_bytes = 0;
static uint64_t     g_stat_madvise_bytes   = 0;

void hf_mmap_get_stats(uint64_t *anon_mb, uint64_t *file_mb, uint64_t *madv_mb) {
  if (anon_mb) *anon_mb = __atomic_load_n(&g_stat_mmap_anon_bytes, __ATOMIC_RELAXED) >> 20;
  if (file_mb) *file_mb = __atomic_load_n(&g_stat_mmap_file_bytes, __ATOMIC_RELAXED) >> 20;
  if (madv_mb) *madv_mb = __atomic_load_n(&g_stat_madvise_bytes, __ATOMIC_RELAXED) >> 20;
}
static void        *g_mmap_4m_cache[HF_MMAP_4M_CACHE_MAX];
static int          g_mmap_4m_cache_cnt = 0;
static Mutex        g_mmap_lock;

void hf_mmap_drain_cache(void) {
  void *ptrs[HF_MMAP_4M_CACHE_MAX];
  int n = 0;
  mutexLock(&g_mmap_lock);
  while (g_mmap_4m_cache_cnt > 0 && n < HF_MMAP_4M_CACHE_MAX) {
    ptrs[n++] = g_mmap_4m_cache[--g_mmap_4m_cache_cnt];
  }
  mutexUnlock(&g_mmap_lock);
  for (int i = 0; i < n; i++) free(ptrs[i]);
}

static size_t align_page_up(size_t n) {
  return (n + HF_MMAP_PAGE - 1) & ~(size_t)(HF_MMAP_PAGE - 1);
}

void *hf_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
  if (len == 0) { errno = EINVAL; return (void *)-1; }
  size_t plen = align_page_up(len);

  if ((flags & BIONIC_MAP_FIXED) && addr != NULL) {
    if (flags & BIONIC_MAP_ANONYMOUS) {
      if (prot != BIONIC_PROT_NONE) memset(addr, 0, len);
      return addr;
    }
    if (fd >= 0) {
      mutexLock(&g_pread_lock);
      off_t cur = lseek(fd, 0, SEEK_CUR);
      off_t sk = lseek(fd, off, SEEK_SET);
      ssize_t got = (sk == (off_t)-1) ? -1 : read_full_locked(fd, addr, len);
      if (cur != (off_t)-1) lseek(fd, cur, SEEK_SET);
      mutexUnlock(&g_pread_lock);
      if (got < 0) got = 0;
      if ((size_t)got < len) memset((uint8_t *)addr + got, 0, len - (size_t)got);
      return addr;
    }
  }

  int is_anon_nonfixed = ((flags & BIONIC_MAP_ANONYMOUS) && !(flags & BIONIC_MAP_FIXED)) ? 1 : 0;
  if (is_anon_nonfixed && ((prot & BIONIC_PROT_EXEC) || (hf_so_get_exec_mmap_mode() && plen >= 0x10000u))) {
    void *ep = hf_so_exec_mmap(plen, prot);
    if (ep) return ep;
  }
  int is_4m = (is_anon_nonfixed && plen == HF_MMAP_4M_SLAB) ? 1 : 0;
  /* Guarantee 64 KB alignment for all anonymous non-fixed mappings (required by
   * patch_ue4_binned_alloc_no_4mb_slab so BinnedAllocFromOS(64 KB) needs no slack). */
  size_t alloc_align = is_anon_nonfixed ? 0x10000u : HF_MMAP_PAGE;

  void *p = NULL;
  if (is_4m) {
    mutexLock(&g_mmap_lock);
    if (g_mmap_4m_cache_cnt > 0) {
      p = g_mmap_4m_cache[--g_mmap_4m_cache_cnt];
    }
    mutexUnlock(&g_mmap_lock);
  }
  if (!p) {
    p = memalign(alloc_align, plen);
  }
  if (!p) {
    hf_mmap_drain_cache();
    p = memalign(alloc_align, plen);
  }
  if (!p && alloc_align > HF_MMAP_PAGE) {
    p = memalign(HF_MMAP_PAGE, plen);
    if (p) {
      hf_log_printf("[mmap] 4KB align fallback -> memalign(%.2f MB) SUCCEEDED\n",
                    (double)plen / (1024.0 * 1024.0));
    }
  }
  if (!p) {
    size_t pc_freed = pcache_release_slab_for_oom();
    hf_mmap_drain_cache();
    p = memalign(alloc_align, plen);
    if (!p && alloc_align > HF_MMAP_PAGE) p = memalign(HF_MMAP_PAGE, plen);
    if (p) {
      hf_log_printf("[mmap] released pcache (%.1f MB) -> memalign(%.2f MB) SUCCEEDED\n",
                    (double)pc_freed / (1024.0 * 1024.0),
                    (double)plen / (1024.0 * 1024.0));
    }
  }
  if (!p) {
    extern void hf_ue4_notify_low_memory(void) __attribute__((weak));
    extern void dkgles_emergency_reclaim(void) __attribute__((weak));
    if (hf_ue4_notify_low_memory) hf_ue4_notify_low_memory();
    if (dkgles_emergency_reclaim) {
      dkgles_emergency_reclaim();
      hf_mmap_drain_cache();
      p = memalign(alloc_align, plen);
      if (!p && alloc_align > HF_MMAP_PAGE) p = memalign(HF_MMAP_PAGE, plen);
      if (p) {
        hf_log_printf("[mmap] reclaimed GPU pools -> memalign(%.2f MB) SUCCEEDED\n",
                      (double)plen / (1024.0 * 1024.0));
      }
    }
  }
  if (!p) {
    hf_log_printf("[mmap/ERR] memalign(%.2f MB, prot=0x%x, flags=0x%x, fd=%d) failed!\n",
                  (double)plen / (1024.0 * 1024.0), prot, flags, fd);
    errno = ENOMEM;
    return (void *)-1;
  }
  if (g_hf_py_trace && g_py_trace_left > 0 && plen >= 65536u) {
    g_py_trace_left--;
    hf_log_printf("[py] mmap(len=%.2f MB prot=0x%x flags=0x%x fd=%d) -> %p\n",
                  (double)plen / (1024.0 * 1024.0), prot, flags, fd, p);
  }

  if (!(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0) {
    mutexLock(&g_pread_lock);
    int rfd = fd;
    if (hf_is_vfd(fd)) {
      int hi = fd - HF_VFD_BASE;
      if (g_vfd_handles[hi].used) {
        rfd = vfd_ensure_os_fd_locked(g_vfd_handles[hi].pool_idx);
      } else {
        rfd = -1;
      }
    }
    ssize_t got = -1;
    if (rfd >= 0) {
      off_t cur = lseek(rfd, 0, SEEK_CUR);
      off_t sk = lseek(rfd, off, SEEK_SET);
      got = (sk == (off_t)-1) ? -1 : read_full_locked(rfd, p, len);
      if (cur != (off_t)-1) lseek(rfd, cur, SEEK_SET);
    }
    mutexUnlock(&g_pread_lock);
    if (got < 0) got = 0;
    if ((size_t)got < plen) memset((uint8_t *)p + got, 0, plen - (size_t)got);
  } else {
    memset(p, 0, plen);
  }

  int is_file = (!(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0) ? 1 : 0;
  mutexLock(&g_mmap_lock);
  mmap_ht_init_locked();
  int recorded = 0;
  if (g_mmap_free_head >= 0) {
    int32_t slot = g_mmap_free_head;
    HfMmapRegion *r = &g_mmap_regions[slot];
    g_mmap_free_head = r->next;
    r->base = (uintptr_t)p;
    r->len = plen;
    r->live_bytes = plen;
    r->in_use = 1;
    r->is_4m_anon = is_4m;
    r->is_file = is_file;
    uint32_t h = mmap_hash((uintptr_t)p);
    r->next = g_mmap_ht[h];
    g_mmap_ht[h] = slot;
    if (is_file) __atomic_add_fetch(&g_stat_mmap_file_bytes, (uint64_t)plen, __ATOMIC_RELAXED);
    else         __atomic_add_fetch(&g_stat_mmap_anon_bytes, (uint64_t)plen, __ATOMIC_RELAXED);
    recorded = 1;
  }
  mutexUnlock(&g_mmap_lock);
  if (!recorded) {
    static int s_mmap_full_warn = 0;
    if (s_mmap_full_warn < 8) {
      s_mmap_full_warn++;
      hf_log_printf("[mmap/WARN] region table full (%d)\n", HF_MMAP_MAX_REGIONS);
    }
  }
  return p;
}

int hf_munmap(void *addr, size_t len) {
  if (!addr || len == 0) return 0;
  if (hf_so_exec_munmap(addr, len)) return 0;
  uintptr_t u_lo = (uintptr_t)addr;
  uintptr_t u_hi = u_lo + align_page_up(len);

  /* O(1) exact-base fast path (99.99% of calls, incl. standalone 64 KB pools). */
  mutexLock(&g_mmap_lock);
  mmap_ht_init_locked();
  uint32_t h = mmap_hash(u_lo);
  int32_t prev = -1;
  int32_t cur = g_mmap_ht[h];
  while (cur >= 0) {
    HfMmapRegion *r = &g_mmap_regions[cur];
    uintptr_t r_lo = r->base;
    uintptr_t r_hi = r_lo + r->len;
    if (r_lo == u_lo && u_hi <= r_hi) {
      size_t ov = (size_t)(u_hi - u_lo);
      if (ov >= r->live_bytes) {
        int cache_4m = r->is_4m_anon;
        int was_file = r->is_file;
        size_t rlen = r->len;
        void *ptr = (void *)r_lo;
        if (prev >= 0) g_mmap_regions[prev].next = r->next;
        else           g_mmap_ht[h] = r->next;
        r->in_use = 0;
        r->live_bytes = 0;
        r->is_4m_anon = 0;
        r->is_file = 0;
        r->next = g_mmap_free_head;
        g_mmap_free_head = cur;
        if (was_file) __atomic_sub_fetch(&g_stat_mmap_file_bytes, (uint64_t)rlen, __ATOMIC_RELAXED);
        else          __atomic_sub_fetch(&g_stat_mmap_anon_bytes, (uint64_t)rlen, __ATOMIC_RELAXED);
        if (cache_4m && g_mmap_4m_cache_cnt < HF_MMAP_4M_CACHE_MAX) {
          g_mmap_4m_cache[g_mmap_4m_cache_cnt++] = ptr;
          ptr = NULL;
        }
        mutexUnlock(&g_mmap_lock);
        if (ptr) free(ptr);
        return 0;
      }
      r->live_bytes -= ov;
      mutexUnlock(&g_mmap_lock);
      return 0;
    }
    prev = cur;
    cur = r->next;
  }
  mutexUnlock(&g_mmap_lock);

  /* Slow path fallback for interior or multi-region unmaps. */
  void *to_free[64];
  int hit_cap = 0;
  do {
    int nfree = 0;
    hit_cap = 0;
    mutexLock(&g_mmap_lock);
    for (uint32_t bi = 0; bi < HF_MMAP_HT_SIZE; bi++) {
      int32_t bp = -1;
      int32_t bc = g_mmap_ht[bi];
      while (bc >= 0) {
        HfMmapRegion *r = &g_mmap_regions[bc];
        int32_t bn = r->next;
        uintptr_t r_lo = r->base;
        uintptr_t r_hi = r_lo + r->len;
        if (u_lo < r_hi && u_hi > r_lo) {
          uintptr_t ov_lo = (u_lo > r_lo) ? u_lo : r_lo;
          uintptr_t ov_hi = (u_hi < r_hi) ? u_hi : r_hi;
          size_t ov = (size_t)(ov_hi - ov_lo);
          if (ov >= r->live_bytes) {
            int cache_4m = r->is_4m_anon;
            int was_file = r->is_file;
            size_t rlen = r->len;
            void *ptr = (void *)r_lo;
            if (bp >= 0) g_mmap_regions[bp].next = bn;
            else         g_mmap_ht[bi] = bn;
            r->in_use = 0;
            r->live_bytes = 0;
            r->is_4m_anon = 0;
            r->is_file = 0;
            r->next = g_mmap_free_head;
            g_mmap_free_head = bc;
            if (was_file) __atomic_sub_fetch(&g_stat_mmap_file_bytes, (uint64_t)rlen, __ATOMIC_RELAXED);
            else          __atomic_sub_fetch(&g_stat_mmap_anon_bytes, (uint64_t)rlen, __ATOMIC_RELAXED);
            if (cache_4m && g_mmap_4m_cache_cnt < HF_MMAP_4M_CACHE_MAX) {
              g_mmap_4m_cache[g_mmap_4m_cache_cnt++] = ptr;
            } else {
              to_free[nfree++] = ptr;
              if (nfree == 64) { hit_cap = 1; break; }
            }
            bc = bn;
            continue;
          }
          r->live_bytes -= ov;
        }
        bp = bc;
        bc = bn;
      }
      if (hit_cap) break;
    }
    mutexUnlock(&g_mmap_lock);

    for (int k = 0; k < nfree; k++) free(to_free[k]);
  } while (hit_cap);
  return 0;
}

int hf_mprotect(void *addr, size_t len, int prot) {
  if (g_hf_py_trace && g_py_trace_left > 0) {
    g_py_trace_left--;
    hf_log_printf("[py] mprotect(%p, %zu, prot=0x%x) ra=%p\n",
                  addr, len, prot, __builtin_return_address(0));
  }
  int r = hf_so_exec_mprotect(addr, len, prot);
  if (r < 0) { errno = ENOMEM; return -1; }
  return 0;
}

int hf_madvise(void *addr, size_t len, int advice) {
  (void)addr;
  if (advice == 4 /* MADV_DONTNEED */ && len > 0) {
    __atomic_add_fetch(&g_stat_madvise_bytes, (uint64_t)len, __ATOMIC_RELAXED);
  }
  return 0;
}

/* =========================================================================
 * Fake fd pipes (for UE4 android_native_app_glue msgpipe / ALooper)
 * Pattern adapted from BanhMi93P/megabonk-nx/source/fakefd.c
 * ========================================================================= */
#define HF_FAKE_FD_BASE 0x40000000
#define HF_MAX_FAKE_FDS 32
#define HF_PIPE_CAP     4096

enum { HF_FD_NONE = 0, HF_FD_PIPE_R, HF_FD_PIPE_W, HF_FD_URANDOM, HF_FD_DEVNULL };

typedef struct { uint8_t buf[HF_PIPE_CAP]; size_t head, len; int refs; } HfPipe;
typedef struct { int kind; HfPipe *pipe; } HfFakeFd;

static HfFakeFd g_fake_fds[HF_MAX_FAKE_FDS];
static Mutex    g_fakefd_lock;
static CondVar  g_fakefd_cond;
static int      g_fakefd_inited = 0;

typedef struct {
  int used;
  int domain;
  int type;
  int proto;
  int nonblock;
  uint16_t bound_port;
} HfFakeSock;
static HfFakeSock g_fake_socks[HF_MAX_SOCK_FDS];

typedef struct {
  int used;
  uint64_t val;
} HfEventFd;
static HfEventFd g_fake_efds[HF_MAX_EFD_FDS];

typedef struct {
  int fd;
  uint32_t events;
  uint64_t data;
} HfEpollEntry;

typedef struct {
  int used;
  HfEpollEntry entries[32];
  int count;
} HfEpoll;
static HfEpoll g_fake_epolls[HF_MAX_EPOLL_FDS];

static void fakefd_once(void) {
  if (!g_fakefd_inited) {
    mutexInit(&g_fakefd_lock);
    condvarInit(&g_fakefd_cond);
    g_fakefd_inited = 1;
  }
}

static int fakefd_alloc_slot(void) {
  for (int i = 0; i < HF_MAX_FAKE_FDS; i++)
    if (g_fake_fds[i].kind == HF_FD_NONE) return i;
  return -1;
}

static int fakefd_open_special(const char *p) {
  if (!p) return -1;
  int kind = HF_FD_NONE;
  if (strcmp(p, "/dev/urandom") == 0 || strcmp(p, "/dev/random") == 0)
    kind = HF_FD_URANDOM;
  else if (strcmp(p, "/dev/null") == 0)
    kind = HF_FD_DEVNULL;
  else
    return -1;
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int slot = fakefd_alloc_slot();
  if (slot < 0) {
    mutexUnlock(&g_fakefd_lock);
    errno = EMFILE;
    return -1;
  }
  g_fake_fds[slot].kind = kind;
  g_fake_fds[slot].pipe = NULL;
  mutexUnlock(&g_fakefd_lock);
  return HF_FAKE_FD_BASE + slot;
}

static int fakefd_fstat_special(int fd, struct hf_bionic_stat *st) {
  fakefd_once();
  int slot = fd - HF_FAKE_FD_BASE;
  mutexLock(&g_fakefd_lock);
  int kind = g_fake_fds[slot].kind;
  mutexUnlock(&g_fakefd_lock);
  if (kind == HF_FD_NONE) { errno = EBADF; return -1; }
  memset(st, 0, sizeof(*st));
  st->st_mode = (kind == HF_FD_URANDOM || kind == HF_FD_DEVNULL)
                    ? (S_IFCHR | 0666)
                    : (S_IFIFO | 0666);
  st->st_nlink = 1;
  st->st_blksize = 4096;
  st->st_rdev = (kind == HF_FD_URANDOM) ? 0x0109 : 0;
  return 0;
}

int hf_fakefd_is_fake(int fd) {
  return fd >= HF_FAKE_FD_BASE && fd < HF_FAKE_FD_BASE + HF_MAX_FAKE_FDS;
}

size_t hf_fakefd_available(int fd) {
  if (!hf_fakefd_is_fake(fd)) return 0;
  fakefd_once();
  int slot = fd - HF_FAKE_FD_BASE;
  mutexLock(&g_fakefd_lock);
  size_t avail = (g_fake_fds[slot].kind == HF_FD_PIPE_R && g_fake_fds[slot].pipe)
                     ? g_fake_fds[slot].pipe->len : 0;
  mutexUnlock(&g_fakefd_lock);
  return avail;
}

int hf_pipe(int fds[2]) {
  if (!fds) { errno = EINVAL; return -1; }
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int r = fakefd_alloc_slot();
  if (r < 0) { mutexUnlock(&g_fakefd_lock); errno = EMFILE; return -1; }
  g_fake_fds[r].kind = HF_FD_PIPE_R;
  int w = fakefd_alloc_slot();
  if (w < 0) { g_fake_fds[r].kind = HF_FD_NONE; mutexUnlock(&g_fakefd_lock); errno = EMFILE; return -1; }
  g_fake_fds[w].kind = HF_FD_PIPE_W;
  HfPipe *p = (HfPipe *)calloc(1, sizeof(HfPipe));
  if (!p) { g_fake_fds[r].kind = g_fake_fds[w].kind = HF_FD_NONE; mutexUnlock(&g_fakefd_lock); errno = ENOMEM; return -1; }
  p->refs = 2;
  g_fake_fds[r].pipe = g_fake_fds[w].pipe = p;
  mutexUnlock(&g_fakefd_lock);
  fds[0] = HF_FAKE_FD_BASE + r;
  fds[1] = HF_FAKE_FD_BASE + w;
  return 0;
}

ssize_t hf_write(int fd, const void *buf, size_t count) {
  if (fd == 1 || fd == 2) {
    static int s_stdio_logs = 0;
    if (buf && count > 0 && s_stdio_logs++ < 400) {
      char tmp[512];
      size_t n = count < 511 ? count : 511;
      memcpy(tmp, buf, n);
      while (n > 0 && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r')) n--;
      tmp[n] = '\0';
      if (n > 0) hf_log_printf("[py/stdio fd=%d] %s\n", fd, tmp);
    }
    return (ssize_t)count;
  }
  if (hf_is_eventfd(fd)) {
    if (!buf || count < 8) { errno = EINVAL; return -1; }
    uint64_t add = 0;
    memcpy(&add, buf, 8);
    fakefd_once();
    int slot = fd - HF_EFD_FD_BASE;
    mutexLock(&g_fakefd_lock);
    if (!g_fake_efds[slot].used) {
      mutexUnlock(&g_fakefd_lock);
      errno = EBADF;
      return -1;
    }
    g_fake_efds[slot].val += add;
    condvarWakeAll(&g_fakefd_cond);
    mutexUnlock(&g_fakefd_lock);
    return 8;
  }
  if (bh3_vloop_is_fd(fd)) {
    return bh3_vloop_send(fd, buf, count, 0);
  }
  if (hf_is_sockfd(fd)) {
    fakefd_once();
    int slot = fd - HF_SOCK_FD_BASE;
    mutexLock(&g_fakefd_lock);
    if (!g_fake_socks[slot].used) {
      mutexUnlock(&g_fakefd_lock);
      errno = EBADF;
      return -1;
    }
    int is_udp = (g_fake_socks[slot].type == 2);
    mutexUnlock(&g_fakefd_lock);
    if (is_udp) return (ssize_t)count;
    errno = 32; /* Bionic EPIPE */
    return -1;
  }
  if (!hf_fakefd_is_fake(fd)) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(fd, 1);
    pcache_invalidate_fd_locked(fd);
    errno = 0;
    ssize_t r = write(fd, buf, count);
    int saved_err = errno;
    mutexUnlock(&g_pread_lock);
    errno = saved_err;
    if (r > 0 && fd > 2 && fd == g_zuzong_log_fd && buf) {
      char tmp[512];
      size_t n = (size_t)r < 511 ? (size_t)r : 511;
      memcpy(tmp, buf, n);
      while (n > 0 && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r')) n--;
      tmp[n] = '\0';
      if (strstr(tmp, "local start screen shown")) nx_clocks_set_boot_boost(0);
      else if (strstr(tmp, "start native local match")) nx_clocks_set_boot_boost(1);
      else if (strstr(tmp, "V6 match graphics restored") || strstr(tmp, "training_ready")) nx_clocks_set_boot_boost(0);
      hf_log_printf("[zuzong] %s\n", tmp);
    } else if (r > 0 && fd > 2 && fd == g_mf_log_fd && buf) {
      static int s_mf_lines = 0;
      if (s_mf_lines++ < 120) {
        char tmp[512];
        size_t n = (size_t)r < 511 ? (size_t)r : 511;
        memcpy(tmp, buf, n);
        while (n > 0 && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r')) n--;
        tmp[n] = '\0';
        if (n > 0) hf_log_printf("[MF] %s\n", tmp);
      }
    } else if (r < 0) {
      static int s_werr = 0;
      if (s_werr++ < 25) {
        hf_log_printf("[io/WERR] write(fd=%d, count=%zu) -> -1 (errno=%d)\n", fd, count, errno);
      }
    }
    return r;
  }
  fakefd_once();
  int slot = fd - HF_FAKE_FD_BASE;
  mutexLock(&g_fakefd_lock);
  if (g_fake_fds[slot].kind == HF_FD_DEVNULL) {
    mutexUnlock(&g_fakefd_lock);
    return (ssize_t)count;
  }
  HfPipe *p = g_fake_fds[slot].pipe;
  if (g_fake_fds[slot].kind != HF_FD_PIPE_W || !p) {
    mutexUnlock(&g_fakefd_lock);
    errno = EBADF;
    return -1;
  }
  size_t wrote = 0;
  const uint8_t *src = (const uint8_t *)buf;
  while (wrote < count && p->len < HF_PIPE_CAP) {
    size_t tail = (p->head + p->len) % HF_PIPE_CAP;
    p->buf[tail] = src[wrote++];
    p->len++;
  }
  condvarWakeAll(&g_fakefd_cond);
  mutexUnlock(&g_fakefd_lock);
  return (ssize_t)wrote;
}

static uint64_t g_pcache_seq_ph = 0;
static int64_t  g_pcache_seq_blk = -1;
static uint8_t  g_pcache_seq_tmp[4u * HF_PCACHE_BLKSZ];

static ssize_t pcache_read_locked(int fd, uint64_t path_hash, void *buf, size_t n, int64_t off,
                                  int is_ro_tracked, int *out_err) {
  if (!path_hash) return -2;
  uint8_t *slab = pcache_ensure_slab_locked();
  if (!slab) return -2; /* sentinel: fall back to uncached I/O */
  uint8_t *dst = (uint8_t *)buf;
  size_t total = 0;
  int have_saved = 0;
  off_t saved_cur = (off_t)-1;
  int saved_err = 0;

  while (total < n) {
    int64_t cur_off = off + (int64_t)total;
    int64_t blk = cur_off & ~((int64_t)HF_PCACHE_BLKSZ - 1LL);
    size_t rel = (size_t)(cur_off - blk);
    size_t want = n - total;
    size_t chunk = (HF_PCACHE_BLKSZ - rel < want) ? (HF_PCACHE_BLKSZ - rel) : want;

    int hit = -1;
    for (int i = 0; i < HF_PCACHE_SLOTS; i++) {
      if (g_pcache[i].valid_len > 0 && g_pcache[i].path_hash == path_hash && g_pcache[i].block_off == blk) {
        hit = i;
        break;
      }
    }
    if (hit < 0) {
      if (fd < 0) {
        if (out_err) *out_err = EBADF;
        return -3; /* sentinel: VFD needs lazy OS fd reopen */
      }
      if (!is_ro_tracked && !have_saved) {
        saved_cur = lseek(fd, 0, SEEK_CUR);
        have_saved = 1;
      }
      int is_seq = ((path_hash == g_pcache_seq_ph &&
                     blk == g_pcache_seq_blk + (int64_t)HF_PCACHE_BLKSZ) ||
                    (want > HF_PCACHE_BLKSZ - rel));
      int run_blks = 1;
      if (is_seq) {
        for (int j = 1; j < 4; j++) {
          int64_t nblk = blk + (int64_t)j * (int64_t)HF_PCACHE_BLKSZ;
          int already = 0;
          for (int i = 0; i < HF_PCACHE_SLOTS; i++) {
            if (g_pcache[i].valid_len > 0 &&
                g_pcache[i].path_hash == path_hash &&
                g_pcache[i].block_off == nblk) {
              already = 1;
              break;
            }
          }
          if (already) break;
          run_blks++;
        }
      }
      if (run_blks > 1) {
        errno = 0;
        u64 rd_t0 = armGetSystemTick();
        off_t sk = lseek(fd, (off_t)blk, SEEK_SET);
        ssize_t got = (sk == (off_t)-1)
                        ? -1
                        : read_full_locked(fd, g_pcache_seq_tmp, (size_t)run_blks * (size_t)HF_PCACHE_BLKSZ);
        saved_err = errno;
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_io_pc_misses, 1, __ATOMIC_RELAXED);
        if (got > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)got, __ATOMIC_RELAXED);
        if (got <= 0) {
          if (have_saved && saved_cur != (off_t)-1) lseek(fd, saved_cur, SEEK_SET);
          if (got == 0) {
            if (out_err) *out_err = 0;
            return (ssize_t)total;
          }
          if (out_err) *out_err = saved_err;
          return (total > 0) ? (ssize_t)total : -1;
        }
        int filled_blks = (int)((got + (ssize_t)HF_PCACHE_BLKSZ - 1) / (ssize_t)HF_PCACHE_BLKSZ);
        for (int j = 0; j < filled_blks; j++) {
          int v = 0;
          for (int i = 1; i < HF_PCACHE_SLOTS; i++) {
            if (g_pcache[i].valid_len <= 0) { v = i; break; }
            if (g_pcache[i].stamp < g_pcache[v].stamp) v = i;
          }
          ssize_t rem = got - (ssize_t)j * (ssize_t)HF_PCACHE_BLKSZ;
          ssize_t slen = (rem < (ssize_t)HF_PCACHE_BLKSZ) ? rem : (ssize_t)HF_PCACHE_BLKSZ;
          memcpy(slab + (size_t)v * (size_t)HF_PCACHE_BLKSZ,
                 g_pcache_seq_tmp + (size_t)j * (size_t)HF_PCACHE_BLKSZ,
                 (size_t)slen);
          g_pcache[v].path_hash = path_hash;
          g_pcache[v].block_off = blk + (int64_t)j * (int64_t)HF_PCACHE_BLKSZ;
          g_pcache[v].valid_len = slen;
          g_pcache[v].stamp = g_pcache_stamp++;
          if (j == 0) hit = v;
        }
      } else {
        int victim = 0;
        for (int i = 1; i < HF_PCACHE_SLOTS; i++) {
          if (g_pcache[i].valid_len <= 0) { victim = i; break; }
          if (g_pcache[i].stamp < g_pcache[victim].stamp) victim = i;
        }
        errno = 0;
        u64 rd_t0 = armGetSystemTick();
        off_t sk = lseek(fd, (off_t)blk, SEEK_SET);
        uint8_t *sptr = slab + (size_t)victim * (size_t)HF_PCACHE_BLKSZ;
        ssize_t got = (sk == (off_t)-1) ? -1 : read_full_locked(fd, sptr, HF_PCACHE_BLKSZ);
        saved_err = errno;
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_io_pc_misses, 1, __ATOMIC_RELAXED);
        if (got > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)got, __ATOMIC_RELAXED);
        if (got <= 0) {
          g_pcache[victim].valid_len = 0;
          if (have_saved && saved_cur != (off_t)-1) lseek(fd, saved_cur, SEEK_SET);
          if (got == 0) {
            if (out_err) *out_err = 0;
            return (ssize_t)total;
          }
          if (out_err) *out_err = saved_err;
          return (total > 0) ? (ssize_t)total : -1;
        }
        g_pcache[victim].path_hash = path_hash;
        g_pcache[victim].block_off = blk;
        g_pcache[victim].valid_len = got;
        hit = victim;
      }
    } else {
      __atomic_add_fetch(&g_io_pc_hits, 1, __ATOMIC_RELAXED);
    }

    g_pcache[hit].stamp = g_pcache_stamp++;
    g_pcache_seq_ph = path_hash;
    g_pcache_seq_blk = blk;
    ssize_t avail = g_pcache[hit].valid_len - (ssize_t)rel;
    if (avail <= 0) break;
    size_t cpy = (chunk < (size_t)avail) ? chunk : (size_t)avail;
    memcpy(dst + total, slab + (size_t)hit * (size_t)HF_PCACHE_BLKSZ + rel, cpy);
    total += cpy;
    if (cpy < chunk || (g_pcache[hit].valid_len < (ssize_t)HF_PCACHE_BLKSZ && rel + cpy >= (size_t)g_pcache[hit].valid_len))
      break;
  }

  if (have_saved && saved_cur != (off_t)-1) lseek(fd, saved_cur, SEEK_SET);
  if (out_err) *out_err = 0;
  return (ssize_t)total;
}

ssize_t hf_read(int fd, void *buf, size_t count) {
  if (apkfs_is_fd(fd)) return apkfs_read(fd, buf, count);
  if (hf_is_vfd(fd)) {
    mutexLock(&g_pread_lock);
    int hi = fd - HF_VFD_BASE;
    if (!g_vfd_handles[hi].used) {
      mutexUnlock(&g_pread_lock);
      errno = EBADF;
      return -1;
    }
    HfVfdHandle *h = &g_vfd_handles[hi];
    int pidx = h->pool_idx;
    HfVfdPoolSlot *sl = &g_vfd_pool[pidx];
    sl->stamp = g_vfd_stamp++;
    int saved_err = 0;
    ssize_t r;
    if (count > 0 && count <= HF_PCACHE_MAX_READ) {
      r = pcache_read_locked(sl->os_fd, sl->h1, buf, count, h->pos, 1, &saved_err);
      if (r == -3) {
        int rfd = vfd_ensure_os_fd_locked(pidx);
        if (!g_vfd_handles[hi].used || rfd < 0) {
          mutexUnlock(&g_pread_lock);
          errno = EIO;
          return -1;
        }
        h = &g_vfd_handles[hi];
        sl = &g_vfd_pool[pidx];
        r = pcache_read_locked(rfd, sl->h1, buf, count, h->pos, 1, &saved_err);
      }
      if (r == -2) {
        int rfd = vfd_ensure_os_fd_locked(pidx);
        if (!g_vfd_handles[hi].used || rfd < 0) {
          mutexUnlock(&g_pread_lock);
          errno = EIO;
          return -1;
        }
        h = &g_vfd_handles[hi];
        errno = 0;
        u64 rd_t0 = armGetSystemTick();
        off_t sk = lseek(rfd, (off_t)h->pos, SEEK_SET);
        r = (sk == (off_t)-1) ? -1 : read_full_locked(rfd, buf, count);
        saved_err = errno;
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
        if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
      }
    } else {
      int rfd = vfd_ensure_os_fd_locked(pidx);
      if (!g_vfd_handles[hi].used || rfd < 0) {
        mutexUnlock(&g_pread_lock);
        errno = EIO;
        return -1;
      }
      h = &g_vfd_handles[hi];
      errno = 0;
      u64 rd_t0 = armGetSystemTick();
      off_t sk = lseek(rfd, (off_t)h->pos, SEEK_SET);
      r = (sk == (off_t)-1) ? -1 : read_full_locked(rfd, buf, count);
      saved_err = errno;
      __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
      if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    }
    if (r > 0) h->pos += (int64_t)r;
    mutexUnlock(&g_pread_lock);
    errno = saved_err;
    if (r > 0) {
      __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    }
    return r;
  }
  if (hf_is_eventfd(fd)) {
    if (!buf || count < 8) { errno = EINVAL; return -1; }
    fakefd_once();
    int slot = fd - HF_EFD_FD_BASE;
    mutexLock(&g_fakefd_lock);
    if (!g_fake_efds[slot].used) {
      mutexUnlock(&g_fakefd_lock);
      errno = EBADF;
      return -1;
    }
    if (g_fake_efds[slot].val > 0) {
      uint64_t v = g_fake_efds[slot].val;
      g_fake_efds[slot].val = 0;
      mutexUnlock(&g_fakefd_lock);
      memcpy(buf, &v, 8);
      return 8;
    }
    mutexUnlock(&g_fakefd_lock);
    errno = 11; /* Bionic EAGAIN */
    return -1;
  }
  if (bh3_vloop_is_fd(fd)) {
    return bh3_vloop_recv(fd, buf, count, 0);
  }
  if (hf_is_sockfd(fd)) {
    errno = 11; /* Bionic EAGAIN */
    return -1;
  }
  if (!hf_fakefd_is_fake(fd)) {
    mutexLock(&g_pread_lock);
    ssize_t r;
    int saved_err = 0;
    if (fd >= 0 && fd < 1024 && g_ro_fd[fd]) {
      if (g_ro_pos[fd] < 0) {
        off_t p = lseek(fd, 0, SEEK_CUR);
        if (p < 0) {
          saved_err = errno;
          mutexUnlock(&g_pread_lock);
          errno = saved_err;
          return -1;
        }
        g_ro_pos[fd] = (int64_t)p;
      }
      if (count > 0 && count <= HF_PCACHE_MAX_READ) {
        uint64_t ph = (fd >= 0 && fd < 1024) ? g_bh3_fd_ino[fd] : 0;
        r = pcache_read_locked(fd, ph, buf, count, g_ro_pos[fd], 1, &saved_err);
        if (r == -2) {
          errno = 0;
          u64 rd_t0 = armGetSystemTick();
          off_t sk = lseek(fd, (off_t)g_ro_pos[fd], SEEK_SET);
          r = (sk == (off_t)-1) ? -1 : read_full_locked(fd, buf, count);
          saved_err = errno;
          __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
          if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
        }
      } else {
        errno = 0;
        u64 rd_t0 = armGetSystemTick();
        off_t sk = lseek(fd, (off_t)g_ro_pos[fd], SEEK_SET);
        r = (sk == (off_t)-1) ? -1 : read_full_locked(fd, buf, count);
        saved_err = errno;
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
        if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
      }
      if (r > 0) g_ro_pos[fd] += (int64_t)r;
    } else {
      errno = 0;
      u64 rd_t0 = armGetSystemTick();
      r = read_full_locked(fd, buf, count);
      saved_err = errno;
      __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
      if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    }
    mutexUnlock(&g_pread_lock);
    errno = saved_err;
    if (r > 0) {
      __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    } else if (r < 0) {
      static int s_rderr = 0;
      if (s_rderr++ < 25) hf_log_printf("[io/ERR] read(fd=%d, n=%zu) -> %zd (errno=%d)\n", fd, count, r, saved_err);
    }
    return r;
  }
  fakefd_once();
  int slot = fd - HF_FAKE_FD_BASE;
  mutexLock(&g_fakefd_lock);
  if (g_fake_fds[slot].kind == HF_FD_URANDOM) {
    mutexUnlock(&g_fakefd_lock);
    if (buf && count) randomGet(buf, count);
    return (ssize_t)count;
  }
  if (g_fake_fds[slot].kind == HF_FD_DEVNULL) {
    mutexUnlock(&g_fakefd_lock);
    return 0;
  }
  HfPipe *p = g_fake_fds[slot].pipe;
  if (g_fake_fds[slot].kind != HF_FD_PIPE_R || !p) {
    mutexUnlock(&g_fakefd_lock);
    errno = EBADF;
    return -1;
  }
  while (p->len == 0 && p->refs > 1)
    condvarWait(&g_fakefd_cond, &g_fakefd_lock);
  size_t got = 0;
  uint8_t *dst = (uint8_t *)buf;
  while (got < count && p->len > 0) {
    dst[got++] = p->buf[p->head];
    p->head = (p->head + 1) % HF_PIPE_CAP;
    p->len--;
  }
  mutexUnlock(&g_fakefd_lock);
  return (ssize_t)got;
}

int hf_isatty(int fd) {
  (void)fd;
  return 0;
}

int hf_dup(int oldfd) {
  if (hf_is_vfd(oldfd)) {
    mutexLock(&g_pread_lock);
    int src = oldfd - HF_VFD_BASE;
    if (!g_vfd_handles[src].used) {
      mutexUnlock(&g_pread_lock);
      errno = EBADF;
      return -1;
    }
    for (int hi = 0; hi < HF_VFD_MAX_OPEN; hi++) {
      if (!g_vfd_handles[hi].used) {
        int pidx = g_vfd_handles[src].pool_idx;
        g_vfd_handles[hi].used = 1;
        g_vfd_handles[hi].pool_idx = pidx;
        g_vfd_handles[hi].pos = g_vfd_handles[src].pos;
        g_vfd_pool[pidx].refcnt++;
        mutexUnlock(&g_pread_lock);
        return HF_VFD_BASE + hi;
      }
    }
    mutexUnlock(&g_pread_lock);
    errno = EMFILE;
    return -1;
  }
  if (!hf_fakefd_is_fake(oldfd)) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(oldfd, 1);
    mutexUnlock(&g_pread_lock);
    int nfd = dup(oldfd);
    if (nfd >= 0) pcache_invalidate_fd_tagged(nfd, "dup");
    return nfd;
  }
  fakefd_once();
  int src = oldfd - HF_FAKE_FD_BASE;
  mutexLock(&g_fakefd_lock);
  int kind = g_fake_fds[src].kind;
  HfPipe *pipe = g_fake_fds[src].pipe;
  if (kind == HF_FD_NONE) {
    mutexUnlock(&g_fakefd_lock);
    errno = EBADF;
    return -1;
  }
  int dst = fakefd_alloc_slot();
  if (dst < 0) {
    mutexUnlock(&g_fakefd_lock);
    errno = EMFILE;
    return -1;
  }
  g_fake_fds[dst].kind = kind;
  g_fake_fds[dst].pipe = pipe;
  if (pipe) pipe->refs++;
  mutexUnlock(&g_fakefd_lock);
  return HF_FAKE_FD_BASE + dst;
}

int hf_dup2(int oldfd, int newfd) {
  if (oldfd == newfd) return newfd;
  if (!hf_fakefd_is_fake(oldfd) && !hf_fakefd_is_fake(newfd)) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(oldfd, 1);
    mutexUnlock(&g_pread_lock);
    pcache_invalidate_fd_tagged(newfd, "dup2");
    int nfd = dup2(oldfd, newfd);
    if (nfd >= 0) pcache_invalidate_fd_tagged(nfd, "dup2-post");
    return nfd;
  }
  return hf_dup(oldfd);
}

FILE *hf_fdopen(int fd, const char *mode) {
  if (fd >= 0 && !hf_fakefd_is_fake(fd) && !apkfs_is_fd(fd)) {
    mutexLock(&g_pread_lock);
    ro_fd_detach_locked(fd, 1);
    pcache_invalidate_fd_locked(fd);
    mutexUnlock(&g_pread_lock);
  }
  FILE *fp = fdopen(fd, mode);
  if (fp && mode && strchr(mode, '+') == NULL && (mode[0] == 'r' || mode[0] == 'w')) {
    setvbuf(fp, NULL, _IOFBF, 131072);
  }
  return fp;
}

int hf_fcntl(int fd, int cmd, ...) {
  if (cmd == 0 /* F_DUPFD */ || cmd == 1030 /* F_DUPFD_CLOEXEC */) {
    return hf_dup(fd);
  }
  if (cmd == 1 /* F_GETFD */ || cmd == 2 /* F_SETFD */) {
    return 0;
  }
  /* POSIX/OFD byte-range file locks for SQLite3 on Horizon OS sdmc: (single-process). */
  if (cmd == 5 /* F_GETLK */ || cmd == 36 /* F_OFD_GETLK */) {
    va_list ap;
    va_start(ap, cmd);
    void *fl = va_arg(ap, void *);
    va_end(ap);
    if (fl) *(int16_t *)fl = 2; /* F_UNLCK */
    return 0;
  }
  if (cmd == 6 /* F_SETLK */ || cmd == 7 /* F_SETLKW */ ||
      cmd == 37 /* F_OFD_SETLK */ || cmd == 38 /* F_OFD_SETLKW */) {
    return 0;
  }
  if (cmd == 3 /* F_GETFL */ || cmd == 4 /* F_SETFL */) {
    if (bh3_vloop_is_fd(fd)) {
      if (cmd == 3) return bh3_vloop_get_nonblock(fd) ? 0x800 : 0;
      va_list ap;
      va_start(ap, cmd);
      long arg = va_arg(ap, long);
      va_end(ap);
      bh3_vloop_set_nonblock(fd, (arg & 0x800) != 0);
      return 0;
    }
    if (hf_is_sockfd(fd)) {
      fakefd_once();
      int slot = fd - HF_SOCK_FD_BASE;
      mutexLock(&g_fakefd_lock);
      if (cmd == 3) {
        int fl = g_fake_socks[slot].nonblock ? 0x800 : 0;
        mutexUnlock(&g_fakefd_lock);
        return fl;
      }
      va_list ap;
      va_start(ap, cmd);
      long arg = va_arg(ap, long);
      va_end(ap);
      g_fake_socks[slot].nonblock = (arg & 0x800) != 0;
      mutexUnlock(&g_fakefd_lock);
      return 0;
    }
    if (hf_fakefd_is_fake(fd) || fd <= 2) return 0;
    return 0;
  }
  if (bh3_vloop_is_fd(fd) || hf_is_sockfd(fd) || hf_is_epollfd(fd) || hf_is_eventfd(fd)) return 0;
  if (hf_fakefd_is_fake(fd) || fd <= 2) {
    errno = EINVAL;
    return -1;
  }
  va_list ap;
  va_start(ap, cmd);
  long arg = va_arg(ap, long);
  va_end(ap);
  return fcntl(fd, cmd, arg);
}

int hf_ioctl(int fd, unsigned long req, ...) {
  if (req == 0x5451ul /* FIOCLEX */ || req == 0x5450ul /* FIONCLEX */) {
    return 0;
  }
  if (req == 0x5421ul /* FIONBIO */ && (bh3_vloop_is_fd(fd) || hf_is_sockfd(fd) || hf_is_epollfd(fd) || hf_is_eventfd(fd))) {
    va_list ap;
    va_start(ap, req);
    int *p = va_arg(ap, int *);
    va_end(ap);
    if (bh3_vloop_is_fd(fd)) {
      bh3_vloop_set_nonblock(fd, (p && *p != 0));
      return 0;
    }
    if (hf_is_sockfd(fd)) {
      fakefd_once();
      int slot = fd - HF_SOCK_FD_BASE;
      mutexLock(&g_fakefd_lock);
      if (p) g_fake_socks[slot].nonblock = (*p != 0);
      mutexUnlock(&g_fakefd_lock);
    }
    return 0;
  }
  if (req == 0x541Bul /* FIONREAD */) {
    va_list ap;
    va_start(ap, req);
    int *out = va_arg(ap, int *);
    va_end(ap);
    if (out) {
      if (bh3_vloop_is_fd(fd)) *out = bh3_vloop_bytes_avail(fd);
      else *out = hf_fakefd_is_fake(fd) ? (int)hf_fakefd_available(fd) : 0;
    }
    return 0;
  }
  errno = 25; /* Bionic ENOTTY */
  return -1;
}

int hf_close(int fd) {
  if (apkfs_is_fd(fd)) return apkfs_close(fd);
  if (hf_is_vfd(fd)) {
    mutexLock(&g_pread_lock);
    int hi = fd - HF_VFD_BASE;
    if (g_vfd_handles[hi].used) {
      int pidx = g_vfd_handles[hi].pool_idx;
      g_vfd_handles[hi].used = 0;
      if (pidx >= 0 && pidx < HF_VFD_POOL_SZ && g_vfd_pool[pidx].refcnt > 0) {
        g_vfd_pool[pidx].refcnt--;
      }
    }
    mutexUnlock(&g_pread_lock);
    return 0;
  }
  if (hf_is_epollfd(fd)) {
    fakefd_once();
    int slot = fd - HF_EPOLL_FD_BASE;
    mutexLock(&g_fakefd_lock);
    memset(&g_fake_epolls[slot], 0, sizeof(g_fake_epolls[slot]));
    condvarWakeAll(&g_fakefd_cond);
    mutexUnlock(&g_fakefd_lock);
    return 0;
  }
  if (hf_is_eventfd(fd)) {
    fakefd_once();
    int slot = fd - HF_EFD_FD_BASE;
    mutexLock(&g_fakefd_lock);
    memset(&g_fake_efds[slot], 0, sizeof(g_fake_efds[slot]));
    condvarWakeAll(&g_fakefd_cond);
    mutexUnlock(&g_fakefd_lock);
    return 0;
  }
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_close(fd);
  if (hf_is_sockfd(fd)) {
    fakefd_once();
    int slot = fd - HF_SOCK_FD_BASE;
    mutexLock(&g_fakefd_lock);
    memset(&g_fake_socks[slot], 0, sizeof(g_fake_socks[slot]));
    mutexUnlock(&g_fakefd_lock);
    return 0;
  }
  if (!hf_fakefd_is_fake(fd)) {
    if (fd >= 0 && fd == g_zuzong_log_fd) g_zuzong_log_fd = -1;
    if (fd >= 0 && fd == g_mf_log_fd) g_mf_log_fd = -1;
    int was_wr = 0;
    for (int i = 0; i < BH3_MAX_WFD; i++) {
      if (g_bh3_wfd[i].path[0] && g_bh3_wfd[i].fd == fd) { was_wr = 1; break; }
    }
    mutexLock(&g_pread_lock);
    bh3_wfd_unregister(fd);
    ro_fd_detach_locked(fd, 0);
    if (was_wr) pcache_invalidate_fd_locked(fd);
    errno = 0;
    int rc = close(fd);
    int saved_err = errno;
    mutexUnlock(&g_pread_lock);
    if (was_wr) neg_stat_invalidate_all();
    errno = saved_err;
    return rc;
  }
  fakefd_once();
  int slot = fd - HF_FAKE_FD_BASE;
  mutexLock(&g_fakefd_lock);
  HfFakeFd *f = &g_fake_fds[slot];
  if (f->pipe && --f->pipe->refs <= 0) free(f->pipe);
  memset(f, 0, sizeof(*f));
  condvarWakeAll(&g_fakefd_cond);
  mutexUnlock(&g_fakefd_lock);
  return 0;
}

/* =========================================================================
 * Offline BSD socket shim (fd 512..639 < FD_SETSIZE=1024 for Python select)
 * ========================================================================= */
static int sock_alloc_locked(int domain, int type, int proto) {
  for (int i = 0; i < HF_MAX_SOCK_FDS; i++) {
    if (!g_fake_socks[i].used) {
      g_fake_socks[i].used = 1;
      g_fake_socks[i].domain = domain;
      g_fake_socks[i].type = type & 0xFF;
      g_fake_socks[i].proto = proto;
      g_fake_socks[i].nonblock = (type & 0x800) != 0;
      g_fake_socks[i].bound_port = 0;
      return i;
    }
  }
  return -1;
}

int hf_socket(int domain, int type, int proto) {
  int stype = type & 0xF;
  if ((domain == 2 /* AF_INET */ || domain == 10 /* AF_INET6 */) && stype == 1 /* SOCK_STREAM */) {
    int fd = bh3_vloop_socket(domain, type, proto);
    static int s_vsock_logs = 0;
    if (s_vsock_logs++ < 16) {
      hf_log_printf("[vloop] socket(dom=%d, type=0x%x, proto=%d) -> fd=%d\n", domain, type, proto, fd);
    }
    return fd;
  }
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int slot = sock_alloc_locked(domain, type, proto);
  mutexUnlock(&g_fakefd_lock);
  if (slot < 0) { errno = EMFILE; return -1; }
  int fd = HF_SOCK_FD_BASE + slot;
  static int s_sock_logs = 0;
  if (s_sock_logs++ < 10) {
    hf_log_printf("[sock] socket(dom=%d, type=0x%x, proto=%d) -> fd=%d\n", domain, type, proto, fd);
  }
  return fd;
}

int hf_socketpair(int domain, int type, int proto, int sv[2]) {
  if (!sv) { errno = EINVAL; return -1; }
  if ((type & 0xF) == 1 /* SOCK_STREAM */) {
    return bh3_vloop_socketpair(domain, type, proto, sv);
  }
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int a = sock_alloc_locked(domain, type, proto);
  if (a < 0) { mutexUnlock(&g_fakefd_lock); errno = EMFILE; return -1; }
  int b = sock_alloc_locked(domain, type, proto);
  if (b < 0) { g_fake_socks[a].used = 0; mutexUnlock(&g_fakefd_lock); errno = EMFILE; return -1; }
  mutexUnlock(&g_fakefd_lock);
  sv[0] = HF_SOCK_FD_BASE + a;
  sv[1] = HF_SOCK_FD_BASE + b;
  return 0;
}

int hf_setsockopt(int fd, int level, int optname, const void *optval, unsigned optlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_setsockopt(fd, level, optname, optval, optlen);
  (void)level; (void)optname; (void)optval; (void)optlen;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  return 0;
}

int hf_getsockopt(int fd, int level, int optname, void *optval, unsigned *optlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_getsockopt(fd, level, optname, optval, optlen);
  (void)level;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  if (optval && optlen && *optlen >= 4) {
    fakefd_once();
    int slot = fd - HF_SOCK_FD_BASE;
    mutexLock(&g_fakefd_lock);
    int stype = g_fake_socks[slot].type;
    mutexUnlock(&g_fakefd_lock);
    int v = 0;
    if (optname == 3 /* SO_TYPE */) v = stype;
    else if (optname == 7 /* SO_SNDBUF */ || optname == 8 /* SO_RCVBUF */) v = 65536;
    *(int *)optval = v;
    *optlen = 4;
  }
  return 0;
}

int hf_bind(int fd, const void *addr, unsigned addrlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_bind(fd, addr, addrlen);
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  fakefd_once();
  int slot = fd - HF_SOCK_FD_BASE;
  uint16_t port = (uint16_t)(40000 + slot);
  if (addr && addrlen >= 4) {
    const uint8_t *b = (const uint8_t *)addr;
    uint16_t p = (uint16_t)(((uint16_t)b[2] << 8) | b[3]);
    if (p != 0) port = p;
  }
  mutexLock(&g_fakefd_lock);
  g_fake_socks[slot].bound_port = port;
  mutexUnlock(&g_fakefd_lock);
  return 0;
}

int hf_listen(int fd, int backlog) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_listen(fd, backlog);
  (void)backlog;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  return 0;
}

int hf_accept(int fd, void *addr, unsigned *addrlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_accept(fd, addr, addrlen);
  (void)addr; (void)addrlen;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  errno = 11; /* Bionic EAGAIN */
  return -1;
}

int hf_connect(int fd, const void *addr, unsigned addrlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_connect(fd, addr, addrlen);
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  if (addr && addrlen >= 8 && *(const uint16_t *)addr == 2 /* AF_INET */) {
    static int s_conn_logs = 0;
    if (s_conn_logs++ < 32) {
      const uint8_t *b = (const uint8_t *)addr;
      unsigned port = ((unsigned)b[2] << 8) | (unsigned)b[3];
      hf_log_printf("[net] connect(fd=%d, %u.%u.%u.%u:%u) -> ENETUNREACH\n",
                    fd, (unsigned)b[4], (unsigned)b[5], (unsigned)b[6], (unsigned)b[7], port);
    }
  }
  errno = 101; /* Bionic ENETUNREACH */
  return -1;
}

ssize_t hf_send(int fd, const void *buf, size_t len, int flags) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_send(fd, buf, len, flags);
  (void)buf; (void)flags;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int is_udp = (g_fake_socks[fd - HF_SOCK_FD_BASE].type == 2);
  mutexUnlock(&g_fakefd_lock);
  if (is_udp) return (ssize_t)len;
  errno = 107; /* Bionic ENOTCONN */
  return -1;
}

ssize_t hf_sendto(int fd, const void *buf, size_t len, int flags, const void *dest, unsigned addrlen) {
  (void)dest; (void)addrlen;
  return hf_send(fd, buf, len, flags);
}

struct HfIovec { void *iov_base; size_t iov_len; };
struct HfMsghdr {
  void *msg_name;
  unsigned msg_namelen;
  unsigned _pad0;
  struct HfIovec *msg_iov;
  size_t msg_iovlen;
  void *msg_control;
  size_t msg_controllen;
  int msg_flags;
};

ssize_t hf_sendmsg(int fd, const void *msg, int flags) {
  if (bh3_vloop_is_fd(fd)) {
    const struct HfMsghdr *mh = (const struct HfMsghdr *)msg;
    if (!mh || !mh->msg_iov) return 0;
    ssize_t total = 0;
    for (size_t i = 0; i < mh->msg_iovlen; i++) {
      if (mh->msg_iov[i].iov_len == 0) continue;
      ssize_t n = bh3_vloop_send(fd, mh->msg_iov[i].iov_base, mh->msg_iov[i].iov_len, flags);
      if (n < 0) return total > 0 ? total : -1;
      total += n;
      if ((size_t)n < mh->msg_iov[i].iov_len) break;
    }
    return total;
  }
  (void)msg; (void)flags;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int is_udp = (g_fake_socks[fd - HF_SOCK_FD_BASE].type == 2);
  mutexUnlock(&g_fakefd_lock);
  if (is_udp) return 0;
  errno = 107; /* Bionic ENOTCONN */
  return -1;
}

ssize_t hf_recv(int fd, void *buf, size_t len, int flags) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_recv(fd, buf, len, flags);
  (void)buf; (void)len; (void)flags;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  errno = 11; /* Bionic EAGAIN */
  return -1;
}

ssize_t hf_recvfrom(int fd, void *buf, size_t len, int flags, void *src, unsigned *addrlen) {
  (void)src; (void)addrlen;
  return hf_recv(fd, buf, len, flags);
}

ssize_t hf_recvmsg(int fd, void *msg, int flags) {
  if (bh3_vloop_is_fd(fd)) {
    const struct HfMsghdr *mh = (const struct HfMsghdr *)msg;
    if (!mh || !mh->msg_iov) return 0;
    ssize_t total = 0;
    for (size_t i = 0; i < mh->msg_iovlen; i++) {
      if (mh->msg_iov[i].iov_len == 0) continue;
      ssize_t n = bh3_vloop_recv(fd, mh->msg_iov[i].iov_base, mh->msg_iov[i].iov_len, flags);
      if (n < 0) return total > 0 ? total : -1;
      total += n;
      if (n == 0 || (size_t)n < mh->msg_iov[i].iov_len) break;
    }
    return total;
  }
  (void)msg; (void)flags;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  errno = 11; /* Bionic EAGAIN */
  return -1;
}

int hf_shutdown(int fd, int how) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_shutdown(fd, how);
  (void)how;
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  return 0;
}

static int sock_fill_loopback(int fd, void *addr, unsigned *addrlen) {
  if (!hf_is_sockfd(fd)) { errno = EBADF; return -1; }
  if (addr && addrlen && *addrlen >= 16) {
    fakefd_once();
    int slot = fd - HF_SOCK_FD_BASE;
    mutexLock(&g_fakefd_lock);
    uint16_t port = g_fake_socks[slot].bound_port;
    mutexUnlock(&g_fakefd_lock);
    if (port == 0) port = (uint16_t)(40000 + slot);
    uint8_t *b = (uint8_t *)addr;
    memset(b, 0, 16);
    b[0] = 2; b[1] = 0; /* AF_INET */
    b[2] = (uint8_t)(port >> 8);
    b[3] = (uint8_t)(port & 0xFF);
    b[4] = 127; b[5] = 0; b[6] = 0; b[7] = 1;
    *addrlen = 16;
  }
  return 0;
}

int hf_getsockname(int fd, void *addr, unsigned *addrlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_getsockname(fd, addr, addrlen);
  return sock_fill_loopback(fd, addr, addrlen);
}

int hf_getpeername(int fd, void *addr, unsigned *addrlen) {
  if (bh3_vloop_is_fd(fd)) return bh3_vloop_getpeername(fd, addr, addrlen);
  return sock_fill_loopback(fd, addr, addrlen);
}

int hf_poll(void *fds_ptr, unsigned long nfds, int timeout_ms) {
  struct HfPollFd { int fd; short events; short revents; };
  if (fds_ptr && nfds > 0) {
    struct HfPollFd *pf = (struct HfPollFd *)fds_ptr;
    int has_vl = 0;
    for (unsigned long i = 0; i < nfds; i++) {
      if (bh3_vloop_is_fd(pf[i].fd)) { has_vl = 1; break; }
    }
    if (has_vl) return bh3_vloop_poll(fds_ptr, nfds, timeout_ms);
    for (unsigned long i = 0; i < nfds; i++) pf[i].revents = 0;
  }
  if (timeout_ms > 0) {
    int ms = timeout_ms > 20 ? 20 : timeout_ms;
    svcSleepThread((uint64_t)ms * 1000000ULL);
  }
  return 0;
}

int hf_select(int nfds, void *rfds, void *wfds, void *efds, void *tv_ptr) {
  if (nfds > BH3_VLOOP_FD_BASE && (rfds || wfds)) {
    const uint64_t *rb = (const uint64_t *)rfds;
    const uint64_t *wb = (const uint64_t *)wfds;
    int widx = BH3_VLOOP_FD_BASE >> 6; /* 512 / 64 = 8 */
    if ((rb && rb[widx]) || (wb && wb[widx])) {
      return bh3_vloop_select(nfds, rfds, wfds, efds, tv_ptr);
    }
  }
  if (nfds > 0) {
    size_t bytes = (size_t)((nfds + 63) / 64) * 8u;
    if (bytes > 128u) bytes = 128u;
    if (rfds) memset(rfds, 0, bytes);
    if (wfds) memset(wfds, 0, bytes);
    if (efds) memset(efds, 0, bytes);
  }
  if (tv_ptr) {
    struct HfTimeval { int64_t tv_sec; int64_t tv_usec; };
    const struct HfTimeval *tv = (const struct HfTimeval *)tv_ptr;
    int64_t us = tv->tv_sec * 1000000LL + tv->tv_usec;
    if (us > 0) {
      if (us > 20000LL) us = 20000LL;
      svcSleepThread((uint64_t)us * 1000ULL);
    }
  }
  return 0;
}

/* =========================================================================
 * Offline epoll + eventfd shim (AArch64 struct epoll_event = 16 bytes)
 * ========================================================================= */
typedef struct {
  uint32_t events;
  uint32_t _pad;
  uint64_t data;
} HfEpollEvent;

int hf_eventfd(unsigned int initval, int flags) {
  (void)flags;
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int slot = -1;
  for (int i = 0; i < HF_MAX_EFD_FDS; i++) {
    if (!g_fake_efds[i].used) {
      g_fake_efds[i].used = 1;
      g_fake_efds[i].val = (uint64_t)initval;
      slot = i;
      break;
    }
  }
  mutexUnlock(&g_fakefd_lock);
  if (slot < 0) { errno = EMFILE; return -1; }
  return HF_EFD_FD_BASE + slot;
}

static int epoll_alloc_fd(void) {
  fakefd_once();
  mutexLock(&g_fakefd_lock);
  int slot = -1;
  for (int i = 0; i < HF_MAX_EPOLL_FDS; i++) {
    if (!g_fake_epolls[i].used) {
      memset(&g_fake_epolls[i], 0, sizeof(g_fake_epolls[i]));
      g_fake_epolls[i].used = 1;
      slot = i;
      break;
    }
  }
  mutexUnlock(&g_fakefd_lock);
  if (slot < 0) { errno = EMFILE; return -1; }
  int fd = HF_EPOLL_FD_BASE + slot;
  static int s_ep_logs = 0;
  if (s_ep_logs++ < 8) {
    hf_log_printf("[epoll] epoll_create -> fd=%d\n", fd);
  }
  return fd;
}

int hf_epoll_create(int size) {
  (void)size;
  return epoll_alloc_fd();
}

int hf_epoll_create1(int flags) {
  (void)flags;
  return epoll_alloc_fd();
}

int hf_epoll_ctl(int epfd, int op, int fd, void *ev_ptr) {
  if (!hf_is_epollfd(epfd)) { errno = EBADF; return -1; }
  fakefd_once();
  int slot = epfd - HF_EPOLL_FD_BASE;
  const HfEpollEvent *ev = (const HfEpollEvent *)ev_ptr;
  mutexLock(&g_fakefd_lock);
  HfEpoll *ep = &g_fake_epolls[slot];
  if (!ep->used) {
    mutexUnlock(&g_fakefd_lock);
    errno = EBADF;
    return -1;
  }
  if (op == 1 /* EPOLL_CTL_ADD */ || op == 3 /* EPOLL_CTL_MOD */) {
    if (!ev) { mutexUnlock(&g_fakefd_lock); errno = EINVAL; return -1; }
    for (int i = 0; i < ep->count; i++) {
      if (ep->entries[i].fd == fd) {
        ep->entries[i].events = ev->events;
        ep->entries[i].data = ev->data;
        mutexUnlock(&g_fakefd_lock);
        return 0;
      }
    }
    if (op == 1 && ep->count < 32) {
      ep->entries[ep->count].fd = fd;
      ep->entries[ep->count].events = ev->events;
      ep->entries[ep->count].data = ev->data;
      ep->count++;
    }
  } else if (op == 2 /* EPOLL_CTL_DEL */) {
    for (int i = 0; i < ep->count; i++) {
      if (ep->entries[i].fd == fd) {
        ep->entries[i] = ep->entries[--ep->count];
        break;
      }
    }
  }
  mutexUnlock(&g_fakefd_lock);
  return 0;
}

static int epoll_scan_locked(const HfEpoll *ep, HfEpollEvent *out, int maxevents) {
  int n = 0;
  for (int i = 0; i < ep->count && n < maxevents; i++) {
    const HfEpollEntry *e = &ep->entries[i];
    if (hf_is_eventfd(e->fd) && (e->events & 1u /* EPOLLIN */)) {
      int eslot = e->fd - HF_EFD_FD_BASE;
      if (g_fake_efds[eslot].used && g_fake_efds[eslot].val > 0) {
        out[n].events = 1u;
        out[n]._pad = 0;
        out[n].data = e->data;
        n++;
      }
    }
  }
  return n;
}

int hf_epoll_wait(int epfd, void *ev_ptr, int maxevents, int timeout_ms) {
  if (!hf_is_epollfd(epfd)) { errno = EBADF; return -1; }
  if (!ev_ptr || maxevents <= 0) return 0;
  fakefd_once();
  int slot = epfd - HF_EPOLL_FD_BASE;
  HfEpollEvent *out = (HfEpollEvent *)ev_ptr;
  mutexLock(&g_fakefd_lock);
  HfEpoll *ep = &g_fake_epolls[slot];
  if (!ep->used) {
    mutexUnlock(&g_fakefd_lock);
    errno = EBADF;
    return -1;
  }
  int n = epoll_scan_locked(ep, out, maxevents);
  if (n == 0 && timeout_ms != 0) {
    int wait_ms = (timeout_ms < 0 || timeout_ms > 20) ? 20 : timeout_ms;
    condvarWaitTimeout(&g_fakefd_cond, &g_fakefd_lock, (uint64_t)wait_ms * 1000000ULL);
    if (ep->used) {
      n = epoll_scan_locked(ep, out, maxevents);
    }
  }
  mutexUnlock(&g_fakefd_lock);
  return n;
}

static char g_io_ring[16][160];
static unsigned g_io_ring_idx = 0;

void hf_io_dump_ring(void) {
  unsigned start = (g_io_ring_idx > 16) ? (g_io_ring_idx - 16) : 0;
  for (unsigned i = start; i < g_io_ring_idx; i++) {
    hf_log_printf("[io/HIST] %s\n", g_io_ring[i & 15]);
  }
}

static void io_ring_push(const char *fmt, ...) {
  if (!g_hf_py_trace) return;
  va_list ap;
  va_start(ap, fmt);
  unsigned slot = g_io_ring_idx++ & 15;
  vsnprintf(g_io_ring[slot], sizeof(g_io_ring[slot]), fmt, ap);
  va_end(ap);
}

/* Thread-safe pread/pwrite/lseek64 with 48x256KB (12 MB) LRU read-ahead cache */
ssize_t hf_pread(int fd, void *buf, size_t n, off_t off) {
  if (apkfs_is_fd(fd)) return apkfs_pread(fd, buf, n, off);
  if (hf_is_vfd(fd)) {
    if (off < 0) { errno = EINVAL; return -1; }
    mutexLock(&g_pread_lock);
    int hi = fd - HF_VFD_BASE;
    if (!g_vfd_handles[hi].used) {
      mutexUnlock(&g_pread_lock);
      errno = EBADF;
      return -1;
    }
    int pidx = g_vfd_handles[hi].pool_idx;
    HfVfdPoolSlot *sl = &g_vfd_pool[pidx];
    sl->stamp = g_vfd_stamp++;
    int saved_err = 0;
    ssize_t r;
    if (n > 0 && n <= HF_PCACHE_MAX_READ) {
      r = pcache_read_locked(sl->os_fd, sl->h1, buf, n, (int64_t)off, 1, &saved_err);
      if (r == -3) {
        int rfd = vfd_ensure_os_fd_locked(pidx);
        if (!g_vfd_handles[hi].used || rfd < 0) {
          mutexUnlock(&g_pread_lock);
          errno = EIO;
          return -1;
        }
        sl = &g_vfd_pool[pidx];
        r = pcache_read_locked(rfd, sl->h1, buf, n, (int64_t)off, 1, &saved_err);
      }
      if (r == -2) {
        int rfd = vfd_ensure_os_fd_locked(pidx);
        if (!g_vfd_handles[hi].used || rfd < 0) {
          mutexUnlock(&g_pread_lock);
          errno = EIO;
          return -1;
        }
        errno = 0;
        u64 rd_t0 = armGetSystemTick();
        off_t sk = lseek(rfd, off, SEEK_SET);
        r = (sk == (off_t)-1) ? -1 : read_full_locked(rfd, buf, n);
        saved_err = errno;
        __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
        if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
      }
    } else {
      int rfd = vfd_ensure_os_fd_locked(pidx);
      if (!g_vfd_handles[hi].used || rfd < 0) {
        mutexUnlock(&g_pread_lock);
        errno = EIO;
        return -1;
      }
      errno = 0;
      u64 rd_t0 = armGetSystemTick();
      off_t sk = lseek(rfd, off, SEEK_SET);
      r = (sk == (off_t)-1) ? -1 : read_full_locked(rfd, buf, n);
      saved_err = errno;
      __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
      if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    }
    mutexUnlock(&g_pread_lock);
    errno = saved_err;
    if (r > 0) {
      __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    }
    return r;
  }
  if (fd < 0 || hf_fakefd_is_fake(fd)) { errno = EBADF; return -1; }
  if (n > 0 && n <= HF_PCACHE_MAX_READ && off >= 0) {
    mutexLock(&g_pread_lock);
    int is_ro = (fd < 1024 && g_ro_fd[fd]) ? 1 : 0;
    uint64_t ph = (fd < 1024) ? g_bh3_fd_ino[fd] : 0;
    int saved_err = 0;
    ssize_t got = pcache_read_locked(fd, ph, buf, n, (int64_t)off, is_ro, &saved_err);
    mutexUnlock(&g_pread_lock);
    if (got != -2) {
      errno = saved_err;
      if (got > 0) {
        __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)got, __ATOMIC_RELAXED);
      }
      if (got < 0) {
        static int s_prpc_err = 0;
        if (s_prpc_err++ < 16) {
          hf_log_printf("[io/SHORT-PC] pread(fd=%d, n=%zu, off=%lld) -> %zd (errno=%d)\n",
                        fd, n, (long long)off, got, saved_err);
        }
      }
      if (g_hf_py_trace)
        io_ring_push("pread(fd=%d off=%lld n=%zu) -> %zd err=%d", fd, (long long)off, n, got, saved_err);
      return got;
    }
  }
  mutexLock(&g_pread_lock);
  int is_ro = (fd >= 0 && fd < 1024 && g_ro_fd[fd]) ? 1 : 0;
  errno = 0;
  u64 rd_t0 = armGetSystemTick();
  off_t cur = is_ro ? (off_t)-1 : lseek(fd, 0, SEEK_CUR);
  off_t sk  = lseek(fd, off, SEEK_SET);
  ssize_t r = (sk == (off_t)-1) ? -1 : read_full_locked(fd, buf, n);
  int saved_err = errno;
  if (!is_ro && cur != (off_t)-1) lseek(fd, cur, SEEK_SET);
  __atomic_add_fetch(&g_io_ticks, armGetSystemTick() - rd_t0, __ATOMIC_RELAXED);
  if (r > 0) __atomic_add_fetch(&g_io_sd_bytes, (uint64_t)r, __ATOMIC_RELAXED);
  mutexUnlock(&g_pread_lock);
  errno = saved_err;
  if (r > 0) {
    __atomic_add_fetch(&g_bh3_io_reads, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_bh3_io_bytes, (uint64_t)r, __ATOMIC_RELAXED);
  }
  if (g_hf_py_trace)
    io_ring_push("pread(fd=%d off=%lld n=%zu) -> %zd err=%d", fd, (long long)off, n, r, saved_err);
  static int s_prerr = 0;
  if (r != (ssize_t)n && s_prerr++ < 25) {
    hf_log_printf("[io/SHORT] pread(fd=%d, n=%zu, off=%lld) -> %zd (sk=%lld errno=%d)\n",
                  fd, n, (long long)off, r, (long long)sk, saved_err);
  }
  return r;
}

ssize_t hf_pread64(int fd, void *buf, size_t n, int64_t off) {
  return hf_pread(fd, buf, n, (off_t)off);
}

ssize_t hf_pwrite(int fd, const void *buf, size_t n, off_t off) {
  if (fd < 0 || hf_fakefd_is_fake(fd)) { errno = EBADF; return -1; }
  mutexLock(&g_pread_lock);
  ro_fd_detach_locked(fd, 1);
  pcache_invalidate_fd_locked(fd);
  off_t cur = lseek(fd, 0, SEEK_CUR);
  off_t sk  = lseek(fd, off, SEEK_SET);
  ssize_t r = (sk == (off_t)-1) ? -1 : write(fd, buf, n);
  int saved_err = errno;
  if (cur != (off_t)-1) lseek(fd, cur, SEEK_SET);
  mutexUnlock(&g_pread_lock);
  errno = saved_err;
  return r;
}

ssize_t hf_pwrite64(int fd, const void *buf, size_t n, int64_t off) {
  return hf_pwrite(fd, buf, n, (off_t)off);
}

static int64_t ro_lseek_locked(int fd, int64_t off, int wh, int *out_err) {
  if (wh == SEEK_SET) {
    if (off < 0) { if (out_err) *out_err = EINVAL; return -1; }
    g_ro_pos[fd] = off;
    if (out_err) *out_err = 0;
    return off;
  }
  if (wh == SEEK_CUR) {
    if (g_ro_pos[fd] < 0) {
      errno = 0;
      off_t p = lseek(fd, 0, SEEK_CUR);
      if (p < 0) { if (out_err) *out_err = errno; return -1; }
      g_ro_pos[fd] = (int64_t)p;
    }
    int64_t np = g_ro_pos[fd] + off;
    if (np < 0) { if (out_err) *out_err = EINVAL; return -1; }
    g_ro_pos[fd] = np;
    if (out_err) *out_err = 0;
    return np;
  }
  errno = 0;
  off_t r = lseek(fd, (off_t)off, wh);
  if (out_err) *out_err = errno;
  if (r != (off_t)-1) g_ro_pos[fd] = (int64_t)r;
  return (int64_t)r;
}

static int64_t vfd_lseek_locked(int fd, int64_t off, int wh, int *out_err) {
  int hi = fd - HF_VFD_BASE;
  if (!g_vfd_handles[hi].used) { if (out_err) *out_err = EBADF; return -1; }
  HfVfdHandle *h = &g_vfd_handles[hi];
  HfVfdPoolSlot *sl = &g_vfd_pool[h->pool_idx];
  int64_t base = (wh == SEEK_SET) ? 0
               : (wh == SEEK_CUR) ? h->pos
               : (wh == SEEK_END) ? sl->size
               : -1;
  if (base < 0) { if (out_err) *out_err = EINVAL; return -1; }
  int64_t np = base + off;
  if (np < 0) { if (out_err) *out_err = EINVAL; return -1; }
  h->pos = np;
  if (out_err) *out_err = 0;
  return np;
}

int64_t hf_lseek64(int fd, int64_t off, int wh) {
  if (apkfs_is_fd(fd)) return (int64_t)apkfs_lseek(fd, (off_t)off, wh);
  int saved_err = 0;
  int64_t r;
  mutexLock(&g_pread_lock);
  if (hf_is_vfd(fd)) {
    r = vfd_lseek_locked(fd, off, wh, &saved_err);
  } else if (fd >= 0 && fd < 1024 && g_ro_fd[fd]) {
    r = ro_lseek_locked(fd, off, wh, &saved_err);
  } else {
    errno = 0;
    r = (int64_t)lseek(fd, (off_t)off, wh);
    saved_err = errno;
  }
  mutexUnlock(&g_pread_lock);
  errno = saved_err;
  static int s_lscnt = 0;
  if (r == -1 || s_lscnt < 10) {
    s_lscnt++;
    hf_log_printf("[io] lseek64(fd=%d, off=%lld, wh=%d) -> %lld\n",
                  fd, (long long)off, wh, (long long)r);
  }
  return r;
}

off_t hf_lseek(int fd, off_t off, int wh) {
  if (apkfs_is_fd(fd)) return apkfs_lseek(fd, off, wh);
  int saved_err = 0;
  off_t r;
  mutexLock(&g_pread_lock);
  if (hf_is_vfd(fd)) {
    r = (off_t)vfd_lseek_locked(fd, (int64_t)off, wh, &saved_err);
  } else if (fd >= 0 && fd < 1024 && g_ro_fd[fd]) {
    r = (off_t)ro_lseek_locked(fd, (int64_t)off, wh, &saved_err);
  } else {
    errno = 0;
    r = lseek(fd, off, wh);
    saved_err = errno;
  }
  mutexUnlock(&g_pread_lock);
  errno = saved_err;
  return r;
}

/* =========================================================================
 * Bionic sysconf() & sysinfo()
 * Android Bionic ARM64 _SC_* numbers differ completely from newlib!
 * (_SC_PAGESIZE is 39 on Bionic, 8 on newlib!)
 * ========================================================================= */
#define HF_BIONIC_SC_CLK_TCK           6
#define HF_BIONIC_SC_PAGESIZE          39
#define HF_BIONIC_SC_PAGE_SIZE         40
#define HF_BIONIC_SC_OPEN_MAX          71
#define HF_BIONIC_SC_NPROCESSORS_CONF  96
#define HF_BIONIC_SC_NPROCESSORS_ONLN  97
#define HF_BIONIC_SC_PHYS_PAGES        98
#define HF_BIONIC_SC_AVPHYS_PAGES      99

long hf_sysconf(int name) {
  switch (name) {
    case HF_BIONIC_SC_CLK_TCK:
      return 100;
    case HF_BIONIC_SC_PAGESIZE:
    case HF_BIONIC_SC_PAGE_SIZE:
    case 8: /* newlib _SC_PAGESIZE fallback */
      return 4096;
    case HF_BIONIC_SC_OPEN_MAX:
      return 1024;
    case HF_BIONIC_SC_NPROCESSORS_CONF:
    case HF_BIONIC_SC_NPROCESSORS_ONLN:
      return 3;
    case HF_BIONIC_SC_PHYS_PAGES: {
      uint64_t total = 0;
      hf_live_mem_bytes(&total, NULL, NULL);
      return (long)(total / 4096ULL);
    }
    case HF_BIONIC_SC_AVPHYS_PAGES: {
      uint64_t avail = 0;
      hf_live_mem_bytes(NULL, NULL, &avail);
      return (long)(avail / 4096ULL);
    }
    default:
      return -1;
  }
}

struct hf_linux_sysinfo {
  int64_t  uptime;
  uint64_t loads[3];
  uint64_t totalram;
  uint64_t freeram;
  uint64_t sharedram;
  uint64_t bufferram;
  uint64_t totalswap;
  uint64_t freeswap;
  uint16_t procs;
  uint16_t pad;
  uint32_t _pad_align;
  uint64_t totalhigh;
  uint64_t freehigh;
  uint32_t mem_unit;
  uint32_t _f_tail;
};

int hf_sysinfo(void *si) {
  if (!si) return -1;
  uint64_t total = 0, avail = 0;
  hf_live_mem_bytes(&total, NULL, &avail);
  struct hf_linux_sysinfo *info = (struct hf_linux_sysinfo *)si;
  memset(info, 0, sizeof(*info));
  info->uptime   = 60;
  info->totalram = total;
  info->freeram  = avail;
  info->procs    = 4;
  info->mem_unit = 1;
  return 0;
}

/* =========================================================================
 * zlib wrappers (pass ZLIB_VERSION cleanly + log errors)
 * ========================================================================= */
int hf_inflateInit_(z_streamp strm, const char *version, int stream_size) {
  int r = inflateInit_(strm, ZLIB_VERSION, stream_size);
  static int s_z1 = 0;
  if (r != Z_OK || s_z1++ < 10) {
    hf_log_printf("[zlib] inflateInit_(ver=%s sz=%d) -> %d\n",
                  version ? version : "?", stream_size, r);
  }
  return r;
}

int hf_inflateInit2_(z_streamp strm, int windowBits, const char *version, int stream_size) {
  int r = inflateInit2_(strm, windowBits, ZLIB_VERSION, stream_size);
  static int s_z2 = 0;
  if (r != Z_OK || s_z2++ < 10) {
    hf_log_printf("[zlib] inflateInit2_(wb=%d ver=%s sz=%d) -> %d\n",
                  windowBits, version ? version : "?", stream_size, r);
  }
  return r;
}

int hf_inflate(z_streamp strm, int flush) {
  uInt in_before = strm ? strm->avail_in : 0;
  uInt out_before = strm ? strm->avail_out : 0;
  int r = inflate(strm, flush);
  static int s_zi = 0;
  if ((r < 0 && r != Z_BUF_ERROR) || s_zi++ < 5) {
    hf_log_printf("[zlib] inflate(in=%u->%u out=%u->%u flush=%d) -> %d msg=%s\n",
                  in_before, strm ? strm->avail_in : 0,
                  out_before, strm ? strm->avail_out : 0,
                  flush, r, (strm && strm->msg) ? strm->msg : "ok");
  }
  return r;
}

int hf_inflateEnd(z_streamp strm) {
  return inflateEnd(strm);
}

/* Legacy fallback resolver (unused when hf_imports.c table is active) */
void *libc_shim_resolve(const char *name) {
  if (!name) return NULL;
  if (strcmp(name, "fopen") == 0) return (void *)hf_fopen;
  if (strcmp(name, "fclose") == 0) return (void *)hf_fclose;
  return NULL;
}
