/* apkfs.c -- O(1) indexed reader for pure-STORED base.apk archive.
 *
 * Scans EOCD + Central Directory once at boot and builds an open-addressing
 * FNV-1a hash table mapping "assets/..." -> (data_offset, file_size).
 * Data reads use a single shared file descriptor guarded by a mutex (or
 * pread on the real fd) with zero per-entry open/close churn on SD FAT32.
 */
#define _GNU_SOURCE
#include "apkfs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch/kernel/mutex.h>

#include "util.h"

typedef struct {
  uint64_t data_off;
  uint64_t lfh_off;
  uint64_t size;
  uint32_t name_off;
  uint16_t name_len;
  uint16_t flags;   /* bit 0: used, bit 1: lfh_resolved */
} ApkEntry;

typedef struct {
  int      in_use;
  uint64_t data_off;
  uint64_t size;
  uint64_t pos;
} ApkVfd;

static char     g_apk_path[512];
static int      g_apk_fd = -1;
static uint64_t g_apk_size = 0;
static int      g_ready = 0;

static ApkEntry *g_ht = NULL;
static uint32_t  g_ht_cap = 0;
static uint32_t  g_entry_count = 0;
static char     *g_names = NULL;
static size_t    g_names_len = 0;
static size_t    g_names_cap = 0;

static ApkVfd g_vfds[APKFS_MAX_FD];
static Mutex  g_io_lock;
static Mutex  g_fd_lock;

/* 12 MB aligned block LRU read-ahead cache (48 x 256 KB) to slash FAT32/SD
 * IPC overhead when Unity's Loading.PreloadManager & AsyncRead stream across
 * 16,243 bundles inside base.apk. */
#define APKFS_BLK_SHIFT   18u
#define APKFS_BLK_SIZE    (1u << APKFS_BLK_SHIFT) /* 256 KB */
#define APKFS_CACHE_SLOTS 48u                     /* 12 MB total */

typedef struct {
  uint64_t blk_idx;
  uint32_t valid_len;
  uint64_t lru_tick;
  int      valid;
} ApkCacheSlot;

static uint8_t      *g_cache_slab = NULL;
static ApkCacheSlot  g_cache_meta[APKFS_CACHE_SLOTS];
static uint64_t      g_lru_clock = 0;
static uint64_t      g_cache_hits = 0;
static uint64_t      g_cache_misses = 0;

static uint16_t rd16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t fnv1a_32(const char *s, size_t len) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < len; i++) {
    h ^= (uint8_t)s[i];
    h *= 16777619u;
  }
  return h;
}

static ssize_t apk_pread_uncached_locked(uint64_t off, void *buf, size_t count) {
  if (g_apk_fd < 0 || off >= g_apk_size) return 0;
  if (off + count > g_apk_size) count = (size_t)(g_apk_size - off);
  if (count == 0) return 0;

  ssize_t total = 0;
  uint8_t *dst = (uint8_t *)buf;
  if (lseek(g_apk_fd, (off_t)off, SEEK_SET) == (off_t)-1)
    return -1;
  while ((size_t)total < count) {
    ssize_t r = read(g_apk_fd, dst + total, count - (size_t)total);
    if (r < 0) {
      if (errno == EINTR) continue;
      return total > 0 ? total : -1;
    }
    if (r == 0) break;
    total += r;
  }
  return total;
}

static ssize_t apk_pread_raw(uint64_t off, void *buf, size_t count) {
  if (g_apk_fd < 0 || off >= g_apk_size) return 0;
  if (off + count > g_apk_size) count = (size_t)(g_apk_size - off);
  if (count == 0) return 0;

  mutexLock(&g_io_lock);
  if (!g_cache_slab || count > (APKFS_BLK_SIZE * 2u)) {
    ssize_t r = apk_pread_uncached_locked(off, buf, count);
    mutexUnlock(&g_io_lock);
    return r;
  }

  uint8_t *dst = (uint8_t *)buf;
  size_t remaining = count;
  uint64_t cur = off;
  ssize_t total = 0;

  while (remaining > 0) {
    uint64_t blk_idx = cur >> APKFS_BLK_SHIFT;
    uint32_t blk_off = (uint32_t)(cur & (APKFS_BLK_SIZE - 1u));
    size_t want = APKFS_BLK_SIZE - blk_off;
    if (want > remaining) want = remaining;

    int hit_slot = -1;
    int evict_slot = 0;
    uint64_t oldest_tick = UINT64_MAX;
    for (uint32_t i = 0; i < APKFS_CACHE_SLOTS; i++) {
      if (g_cache_meta[i].valid && g_cache_meta[i].blk_idx == blk_idx) {
        hit_slot = (int)i;
        break;
      }
      if (!g_cache_meta[i].valid) {
        evict_slot = (int)i;
        oldest_tick = 0;
      } else if (g_cache_meta[i].lru_tick < oldest_tick) {
        oldest_tick = g_cache_meta[i].lru_tick;
        evict_slot = (int)i;
      }
    }

    int slot = hit_slot;
    if (slot >= 0) {
      g_cache_hits++;
    } else {
      slot = evict_slot;
      uint64_t blk_start = blk_idx << APKFS_BLK_SHIFT;
      size_t to_read = APKFS_BLK_SIZE;
      if (blk_start + to_read > g_apk_size)
        to_read = (size_t)(g_apk_size - blk_start);
      uint8_t *slot_buf = g_cache_slab + (size_t)slot * APKFS_BLK_SIZE;
      ssize_t rr = apk_pread_uncached_locked(blk_start, slot_buf, to_read);
      if (rr <= 0) {
        mutexUnlock(&g_io_lock);
        return total > 0 ? total : rr;
      }
      g_cache_meta[slot].valid = 1;
      g_cache_meta[slot].blk_idx = blk_idx;
      g_cache_meta[slot].valid_len = (uint32_t)rr;
      g_cache_misses++;
    }

    g_cache_meta[slot].lru_tick = ++g_lru_clock;
    uint32_t vlen = g_cache_meta[slot].valid_len;
    if (blk_off >= vlen)
      break;
    size_t avail = vlen - blk_off;
    size_t take = (want < avail) ? want : avail;
    memcpy(dst + total,
           g_cache_slab + (size_t)slot * APKFS_BLK_SIZE + blk_off,
           take);
    total += (ssize_t)take;
    cur += take;
    remaining -= take;
    if (take < want)
      break;
  }

  uint64_t ops = g_cache_hits + g_cache_misses;
  if (ops == 5000ull || (ops > 0 && (ops % 20000ull) == 0)) {
    double pct = (double)g_cache_hits * 100.0 / (double)ops;
    uint64_t h = g_cache_hits, m = g_cache_misses;
    mutexUnlock(&g_io_lock);
    debugPrintf("[apkfs] cache: hits=%llu misses=%llu (%.1f%%)\n",
                (unsigned long long)h, (unsigned long long)m, pct);
    return total;
  }

  mutexUnlock(&g_io_lock);
  return total;
}

static void ht_insert(const char *name, uint16_t nlen, uint64_t lfh_off, uint64_t data_off, uint64_t size) {
  if (g_names_len + nlen + 1 > g_names_cap) {
    size_t ncap = g_names_cap ? g_names_cap * 2 : 1024 * 1024;
    while (ncap < g_names_len + nlen + 1) ncap *= 2;
    char *nn = (char *)realloc(g_names, ncap);
    if (!nn) return;
    g_names = nn;
    g_names_cap = ncap;
  }
  uint32_t noff = (uint32_t)g_names_len;
  memcpy(g_names + noff, name, nlen);
  g_names[noff + nlen] = '\0';
  g_names_len += nlen + 1;

  uint32_t mask = g_ht_cap - 1;
  uint32_t idx = fnv1a_32(name, nlen) & mask;
  while (g_ht[idx].flags & 1u) {
    if (g_ht[idx].name_len == nlen &&
        memcmp(g_names + g_ht[idx].name_off, name, nlen) == 0) {
      g_ht[idx].data_off = data_off;
      g_ht[idx].lfh_off  = lfh_off;
      g_ht[idx].size     = size;
      g_ht[idx].flags    = 1u;
      return;
    }
    idx = (idx + 1) & mask;
  }
  g_ht[idx].data_off = data_off;
  g_ht[idx].lfh_off  = lfh_off;
  g_ht[idx].size     = size;
  g_ht[idx].name_off = noff;
  g_ht[idx].name_len = nlen;
  g_ht[idx].flags    = 1u;
  g_entry_count++;
}

int apkfs_init(const char *root) {
  if (g_ready) return 1;
  if (!root || !root[0]) return 0;

  snprintf(g_apk_path, sizeof(g_apk_path), "%s/base.apk", root);
  int fd = open(g_apk_path, O_RDONLY);
  if (fd < 0) {
    debugPrintf("[apkfs] %s not found (will use loose assets/)\n", g_apk_path);
    return 0;
  }

  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 22) {
    close(fd);
    debugPrintf("[apkfs] invalid base.apk size\n");
    return 0;
  }

  g_apk_fd = fd;
  g_apk_size = (uint64_t)st.st_size;

  /* Read tail up to 66 KB to find EOCD signature 0x06054b50 */
  size_t tail_sz = (g_apk_size < 65558u) ? (size_t)g_apk_size : 65558u;
  uint8_t *tail = (uint8_t *)malloc(tail_sz);
  if (!tail) { close(fd); g_apk_fd = -1; return 0; }
  if (apk_pread_raw(g_apk_size - tail_sz, tail, tail_sz) != (ssize_t)tail_sz) {
    free(tail); close(fd); g_apk_fd = -1; return 0;
  }

  int eocd_pos = -1;
  for (int i = (int)tail_sz - 22; i >= 0; i--) {
    if (tail[i] == 0x50 && tail[i+1] == 0x4b &&
        tail[i+2] == 0x05 && tail[i+3] == 0x06) {
      eocd_pos = i;
      break;
    }
  }
  if (eocd_pos < 0) {
    debugPrintf("[apkfs] EOCD signature not found in %s\n", g_apk_path);
    free(tail); close(fd); g_apk_fd = -1; return 0;
  }

  uint16_t num_entries = rd16(tail + eocd_pos + 10);
  uint32_t cd_size     = rd32(tail + eocd_pos + 12);
  uint32_t cd_off      = rd32(tail + eocd_pos + 16);
  free(tail);

  if (num_entries == 0 || cd_size == 0 || (uint64_t)cd_off + cd_size > g_apk_size) {
    debugPrintf("[apkfs] invalid CD (entries=%u size=%u off=%u)\n",
                (unsigned)num_entries, (unsigned)cd_size, (unsigned)cd_off);
    close(fd); g_apk_fd = -1; return 0;
  }

  uint8_t *cd = (uint8_t *)malloc(cd_size);
  if (!cd) { close(fd); g_apk_fd = -1; return 0; }
  if (apk_pread_raw(cd_off, cd, cd_size) != (ssize_t)cd_size) {
    free(cd); close(fd); g_apk_fd = -1; return 0;
  }

  /* Power-of-two table at <= 50% load factor */
  g_ht_cap = 1024;
  while (g_ht_cap < (uint32_t)num_entries * 2u) g_ht_cap <<= 1;
  g_ht = (ApkEntry *)calloc(g_ht_cap, sizeof(ApkEntry));
  g_names_cap = 2 * 1024 * 1024;
  g_names = (char *)malloc(g_names_cap);
  if (!g_ht || !g_names) {
    free(cd); free(g_ht); free(g_names); g_ht = NULL; g_names = NULL;
    close(fd); g_apk_fd = -1; return 0;
  }

  /* Walk CD entries and record lfh_off + estimated data_off.
   * Exact LFH name_len/extra_len is resolved lazily per entry in apkfs_lookup()
   * so zipaligned APKs with per-entry LFH padding always read the right offset. */
  uint32_t pos = 0;
  uint32_t skipped_comp = 0;
  for (uint16_t i = 0; i < num_entries && pos + 46 <= cd_size; i++) {
    if (rd32(cd + pos) != 0x02014b50u) break;
    uint16_t method    = rd16(cd + pos + 10);
    uint32_t comp_sz   = rd32(cd + pos + 20);
    uint32_t uncomp_sz = rd32(cd + pos + 24);
    uint16_t nlen      = rd16(cd + pos + 28);
    uint16_t elen      = rd16(cd + pos + 30);
    uint16_t clen      = rd16(cd + pos + 32);
    uint32_t lfh_off   = rd32(cd + pos + 42);
    if (pos + 46 + nlen + elen + clen > cd_size) break;

    const char *nm = (const char *)(cd + pos + 46);
    if (method == 0 && comp_sz == uncomp_sz && nlen > 0 && nm[nlen - 1] != '/') {
      uint64_t data_off = (uint64_t)lfh_off + 30u + (uint64_t)nlen + (uint64_t)elen;
      if ((uint64_t)lfh_off + 30u <= g_apk_size)
        ht_insert(nm, nlen, (uint64_t)lfh_off, data_off, uncomp_sz);
    } else if (method != 0) {
      skipped_comp++;
    }
    pos += 46u + nlen + elen + clen;
  }

  free(cd);
  if (!g_cache_slab) {
    g_cache_slab = (uint8_t *)malloc((size_t)APKFS_CACHE_SLOTS * APKFS_BLK_SIZE);
    memset(g_cache_meta, 0, sizeof(g_cache_meta));
  }
  g_ready = 1;
  debugPrintf("[apkfs] READY: %s (%.2f MB, %u STORED entries indexed, %u compressed skipped, ht=%u, names=%.2f MB, cache=%u MB)\n",
              g_apk_path, (double)g_apk_size / (1024.0 * 1024.0),
              (unsigned)g_entry_count, (unsigned)skipped_comp,
              (unsigned)g_ht_cap, (double)g_names_len / (1024.0 * 1024.0),
              g_cache_slab ? (unsigned)((APKFS_CACHE_SLOTS * APKFS_BLK_SIZE) >> 20) : 0u);
  return 1;
}

int apkfs_ready(void) { return g_ready; }
uint64_t apkfs_archive_size(void) { return g_apk_size; }
uint32_t apkfs_entry_count(void) { return g_entry_count; }
const char *apkfs_archive_path(void) { return g_apk_path; }

int apkfs_extract_asset_rel(const char *path, char *out, size_t cap) {
  if (!path || !out || cap < 16) return 0;

  /* 1. Match "!/assets/" (jar:file:///.../base.apk!/assets/...) */
  const char *p = strstr(path, "!/assets/");
  if (p) {
    const char *rel = p + 9;
    snprintf(out, cap, "assets/%s", rel);
    return 1;
  }
  /* 2. Match "android_asset/" */
  p = strstr(path, "android_asset/");
  if (p) {
    const char *rel = p + 14;
    snprintf(out, cap, "assets/%s", rel);
    return 1;
  }
  /* 3. Match "/assets/" anywhere inside our app root or /data/ */
  p = strstr(path, "/assets/");
  if (p) {
    const char *rel = p + 8;
    snprintf(out, cap, "assets/%s", rel);
    return 1;
  }
  /* 4. Match leading "assets/" */
  if (strncmp(path, "assets/", 7) == 0) {
    snprintf(out, cap, "%s", path);
    return 1;
  }
  return 0;
}

int apkfs_lookup(const char *asset_path, uint64_t *out_off, uint64_t *out_size) {
  if (!g_ready || !asset_path || !asset_path[0]) return 0;
  size_t len = strlen(asset_path);
  while (len > 0 && asset_path[len - 1] == '/') len--;
  if (len == 0) return 0;
  uint32_t mask = g_ht_cap - 1;
  uint32_t idx = fnv1a_32(asset_path, len) & mask;
  int found = 0;
  uint32_t hit = 0;
  uint64_t lfh_off = 0, data_off = 0, sz = 0;
  int resolved = 0;

  mutexLock(&g_fd_lock);
  while (g_ht[idx].flags & 1u) {
    if (g_ht[idx].name_len == len &&
        memcmp(g_names + g_ht[idx].name_off, asset_path, len) == 0) {
      found    = 1;
      hit      = idx;
      lfh_off  = g_ht[idx].lfh_off;
      data_off = g_ht[idx].data_off;
      sz       = g_ht[idx].size;
      resolved = (g_ht[idx].flags & 2u) != 0;
      break;
    }
    idx = (idx + 1) & mask;
  }
  mutexUnlock(&g_fd_lock);

  if (!found) return 0;

  if (!resolved) {
    uint8_t lfh[30];
    if (apk_pread_raw(lfh_off, lfh, 30) == 30 && rd32(lfh) == 0x04034b50u) {
      uint16_t lfh_nlen = rd16(lfh + 26);
      uint16_t lfh_elen = rd16(lfh + 28);
      uint64_t exact_off = lfh_off + 30u + (uint64_t)lfh_nlen + (uint64_t)lfh_elen;
      if (exact_off + sz > g_apk_size) return 0;
      data_off = exact_off;
      mutexLock(&g_fd_lock);
      g_ht[hit].data_off = exact_off;
      g_ht[hit].flags |= 2u;
      mutexUnlock(&g_fd_lock);
    } else if (data_off + sz > g_apk_size) {
      return 0;
    }
  } else if (data_off + sz > g_apk_size) {
    return 0;
  }

  if (out_off)  *out_off  = data_off;
  if (out_size) *out_size = sz;
  return 1;
}

int apkfs_has_dir(const char *asset_dir) {
  if (!g_ready || !asset_dir || !asset_dir[0]) return 0;
  size_t len = strlen(asset_dir);
  while (len > 0 && asset_dir[len - 1] == '/') len--;
  if (len == 0) return 0;
  if (len == 6 && memcmp(asset_dir, "assets", 6) == 0) return g_entry_count > 0;
  for (uint32_t i = 0; i < g_ht_cap; i++) {
    if (!(g_ht[i].flags & 1u)) continue;
    if (g_ht[i].name_len > len &&
        g_names[g_ht[i].name_off + len] == '/' &&
        memcmp(g_names + g_ht[i].name_off, asset_dir, len) == 0)
      return 1;
  }
  return 0;
}

int apkfs_list_dir(const char *asset_dir, char names[][128], int max_names) {
  if (!g_ready || !asset_dir || !asset_dir[0] || !names || max_names <= 0) return 0;
  size_t len = strlen(asset_dir);
  while (len > 0 && asset_dir[len - 1] == '/') len--;
  if (len == 0) return 0;
  int found = 0;
  for (uint32_t i = 0; i < g_ht_cap && found < max_names; i++) {
    if (!(g_ht[i].flags & 1u)) continue;
    if (g_ht[i].name_len <= len + 1) continue;
    const char *nm = g_names + g_ht[i].name_off;
    if (nm[len] != '/' || memcmp(nm, asset_dir, len) != 0) continue;
    const char *child = nm + len + 1;
    size_t clen = g_ht[i].name_len - (len + 1);
    const char *sl = (const char *)memchr(child, '/', clen);
    if (sl) clen = (size_t)(sl - child);
    if (clen == 0) continue;
    if (clen >= 128) clen = 127;
    int dup = 0;
    for (int k = 0; k < found; k++) {
      if (strlen(names[k]) == clen && memcmp(names[k], child, clen) == 0) {
        dup = 1;
        break;
      }
    }
    if (!dup) {
      memcpy(names[found], child, clen);
      names[found][clen] = '\0';
      found++;
    }
  }
  return found;
}

int apkfs_is_fd(int fd) {
  return fd >= APKFS_FD_BASE && fd < APKFS_FD_BASE + APKFS_MAX_FD;
}

int apkfs_open(const char *asset_path) {
  uint64_t off = 0, sz = 0;
  if (!apkfs_lookup(asset_path, &off, &sz)) return -1;

  mutexLock(&g_fd_lock);
  int slot = -1;
  for (int i = 0; i < APKFS_MAX_FD; i++) {
    if (!g_vfds[i].in_use) { slot = i; break; }
  }
  if (slot < 0) {
    mutexUnlock(&g_fd_lock);
    errno = EMFILE;
    return -1;
  }
  g_vfds[slot].in_use = 1;
  g_vfds[slot].data_off = off;
  g_vfds[slot].size = sz;
  g_vfds[slot].pos = 0;
  mutexUnlock(&g_fd_lock);
  return APKFS_FD_BASE + slot;
}

int apkfs_dup(int fd) {
  if (!apkfs_is_fd(fd)) { errno = EBADF; return -1; }
  int src = fd - APKFS_FD_BASE;
  mutexLock(&g_fd_lock);
  if (!g_vfds[src].in_use) {
    mutexUnlock(&g_fd_lock);
    errno = EBADF;
    return -1;
  }
  int slot = -1;
  for (int i = 0; i < APKFS_MAX_FD; i++) {
    if (!g_vfds[i].in_use) { slot = i; break; }
  }
  if (slot < 0) {
    mutexUnlock(&g_fd_lock);
    errno = EMFILE;
    return -1;
  }
  g_vfds[slot] = g_vfds[src];
  mutexUnlock(&g_fd_lock);
  return APKFS_FD_BASE + slot;
}

ssize_t apkfs_pread(int fd, void *buf, size_t count, off_t offset) {
  if (!apkfs_is_fd(fd) || offset < 0) { errno = EBADF; return -1; }
  int slot = fd - APKFS_FD_BASE;
  uint64_t doff, dsz;
  mutexLock(&g_fd_lock);
  if (!g_vfds[slot].in_use) { mutexUnlock(&g_fd_lock); errno = EBADF; return -1; }
  doff = g_vfds[slot].data_off;
  dsz  = g_vfds[slot].size;
  mutexUnlock(&g_fd_lock);

  if ((uint64_t)offset >= dsz) return 0;
  if ((uint64_t)offset + count > dsz) count = (size_t)(dsz - (uint64_t)offset);
  return apk_pread_raw(doff + (uint64_t)offset, buf, count);
}

ssize_t apkfs_read(int fd, void *buf, size_t count) {
  if (!apkfs_is_fd(fd)) { errno = EBADF; return -1; }
  int slot = fd - APKFS_FD_BASE;
  uint64_t doff, dsz, cur;
  mutexLock(&g_fd_lock);
  if (!g_vfds[slot].in_use) { mutexUnlock(&g_fd_lock); errno = EBADF; return -1; }
  doff = g_vfds[slot].data_off;
  dsz  = g_vfds[slot].size;
  cur  = g_vfds[slot].pos;
  mutexUnlock(&g_fd_lock);

  if (cur >= dsz) return 0;
  if (cur + count > dsz) count = (size_t)(dsz - cur);
  ssize_t r = apk_pread_raw(doff + cur, buf, count);
  if (r > 0) {
    mutexLock(&g_fd_lock);
    if (g_vfds[slot].in_use) g_vfds[slot].pos += (uint64_t)r;
    mutexUnlock(&g_fd_lock);
  }
  return r;
}

off_t apkfs_lseek(int fd, off_t offset, int whence) {
  if (!apkfs_is_fd(fd)) { errno = EBADF; return (off_t)-1; }
  int slot = fd - APKFS_FD_BASE;
  mutexLock(&g_fd_lock);
  if (!g_vfds[slot].in_use) { mutexUnlock(&g_fd_lock); errno = EBADF; return (off_t)-1; }
  int64_t next = 0;
  if (whence == SEEK_SET)      next = (int64_t)offset;
  else if (whence == SEEK_CUR) next = (int64_t)g_vfds[slot].pos + (int64_t)offset;
  else if (whence == SEEK_END) next = (int64_t)g_vfds[slot].size + (int64_t)offset;
  else { mutexUnlock(&g_fd_lock); errno = EINVAL; return (off_t)-1; }
  if (next < 0) { mutexUnlock(&g_fd_lock); errno = EINVAL; return (off_t)-1; }
  g_vfds[slot].pos = (uint64_t)next;
  mutexUnlock(&g_fd_lock);
  return (off_t)next;
}

int apkfs_fstat_size(int fd, uint64_t *out_size) {
  if (!apkfs_is_fd(fd)) return -1;
  int slot = fd - APKFS_FD_BASE;
  mutexLock(&g_fd_lock);
  if (!g_vfds[slot].in_use) { mutexUnlock(&g_fd_lock); return -1; }
  if (out_size) *out_size = g_vfds[slot].size;
  mutexUnlock(&g_fd_lock);
  return 0;
}

int apkfs_close(int fd) {
  if (!apkfs_is_fd(fd)) { errno = EBADF; return -1; }
  int slot = fd - APKFS_FD_BASE;
  mutexLock(&g_fd_lock);
  if (!g_vfds[slot].in_use) { mutexUnlock(&g_fd_lock); errno = EBADF; return -1; }
  g_vfds[slot].in_use = 0;
  mutexUnlock(&g_fd_lock);
  return 0;
}

static int apkfs_cookie_read(void *cookie, char *buf, size_t n) {
  int fd = (int)(intptr_t)cookie;
  if (n == 0) return 0;
  return (int)apkfs_read(fd, buf, n);
}

static fpos_t apkfs_cookie_seek(void *cookie, fpos_t off, int whence) {
  int fd = (int)(intptr_t)cookie;
  return (fpos_t)apkfs_lseek(fd, (off_t)off, whence);
}

static int apkfs_cookie_close(void *cookie) {
  int fd = (int)(intptr_t)cookie;
  return apkfs_close(fd);
}

FILE *apkfs_fopen(const char *asset_path) {
  int fd = apkfs_open(asset_path);
  if (fd < 0) return NULL;
  FILE *fp = funopen((void *)(intptr_t)fd,
                     apkfs_cookie_read, NULL,
                     apkfs_cookie_seek, apkfs_cookie_close);
  if (!fp) {
    apkfs_close(fd);
    return NULL;
  }
  return fp;
}
