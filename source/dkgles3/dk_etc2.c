/* dk_etc2.c -- Standalone ETC1/ETC2/EAC software decoder for dkgles3 (ZERO Mesa).
 * Tegra X1 GM20B lacks reliable native ETC2 hardware decoding across texture sizes.
 * Linear opaque ETC1/ETC2 decodes straight to BGR565 (2 BPP, 50% VRAM/bandwidth). */
#include "dk_internal.h"
#include "../hf_log.h"

#include <stdint.h>
#include <string.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

static inline uint8_t clamp_u8(int v) {
  return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static const int kEtc1Mod[8][4] = {
    { 2, 8, -2, -8 },       { 5, 17, -5, -17 },
    { 9, 29, -9, -29 },     { 13, 42, -13, -42 },
    { 18, 60, -18, -60 },   { 24, 80, -24, -80 },
    { 33, 106, -33, -106 }, { 47, 183, -47, -183 },
};

static const int kEacMod[16][8] = {
    { -3, -6, -9, -15, 2, 5, 8, 14 },
    { -3, -7, -10, -13, 2, 6, 9, 12 },
    { -2, -5, -8, -13, 1, 4, 7, 12 },
    { -2, -4, -6, -13, 1, 3, 5, 12 },
    { -3, -6, -8, -12, 2, 5, 7, 11 },
    { -3, -7, -9, -11, 2, 6, 8, 10 },
    { -4, -7, -8, -11, 3, 6, 7, 10 },
    { -3, -5, -8, -11, 2, 4, 7, 10 },
    { -2, -6, -8, -10, 1, 5, 7, 9 },
    { -2, -5, -8, -10, 1, 4, 7, 9 },
    { -2, -4, -8, -10, 1, 3, 7, 9 },
    { -2, -5, -7, -10, 1, 4, 6, 9 },
    { -3, -4, -7, -10, 2, 3, 6, 9 },
    { -1, -2, -3, -10, 0, 1, 2, 9 },
    { -4, -6, -8, -9, 3, 5, 7, 8 },
    { -3, -5, -7, -9, 2, 4, 6, 8 },
};

static const int kEtc2Dist[8] = { 3, 6, 11, 16, 23, 32, 41, 64 };

static inline uint8_t e4(uint32_t v) { return (uint8_t)((v << 4) | v); }
static inline uint8_t e5(uint32_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static inline uint8_t e6(uint32_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static inline uint8_t e7(uint32_t v) { return (uint8_t)((v << 1) | (v >> 6)); }

static void decode_etc2_rgb_block(const uint8_t b[8], uint8_t out[16][4]) {
  int diff = (b[3] >> 1) & 1;
  int flip = b[3] & 1;
  uint32_t pix = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) |
                 ((uint32_t)b[6] << 8) | (uint32_t)b[7];

  if (diff) {
    int r0 = b[0] >> 3;
    int g0 = b[1] >> 3;
    int b0 = b[2] >> 3;
    int dr = (b[0] & 7); if (dr >= 4) dr -= 8;
    int dg = (b[1] & 7); if (dg >= 4) dg -= 8;
    int db = (b[2] & 7); if (db >= 4) db -= 8;
    int r1 = r0 + dr, g1 = g0 + dg, b1 = b0 + db;

    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | b[i];

    if (r1 < 0 || r1 > 31) {
      /* T mode (OpenGL ES 3.0+ Spec Table C.5) */
      uint8_t c0[3] = {
          e4((uint32_t)((((v >> 59) & 3) << 2) | ((v >> 56) & 3))),
          e4((uint32_t)((v >> 52) & 0xF)),
          e4((uint32_t)((v >> 48) & 0xF)),
      };
      uint8_t c1[3] = {
          e4((uint32_t)((v >> 44) & 0xF)),
          e4((uint32_t)((v >> 40) & 0xF)),
          e4((uint32_t)((v >> 36) & 0xF)),
      };
      int di = (int)((((v >> 34) & 3) << 1) | ((v >> 32) & 1));
      int d = kEtc2Dist[di];
      uint8_t pal[4][3] = {
          { c0[0], c0[1], c0[2] },
          { clamp_u8(c1[0] + d), clamp_u8(c1[1] + d), clamp_u8(c1[2] + d) },
          { c1[0], c1[1], c1[2] },
          { clamp_u8(c1[0] - d), clamp_u8(c1[1] - d), clamp_u8(c1[2] - d) },
      };
      for (int i = 0; i < 16; i++) {
        int idx = (((pix >> (16 + i)) & 1) << 1) | ((pix >> i) & 1);
        out[i][0] = pal[idx][0]; out[i][1] = pal[idx][1]; out[i][2] = pal[idx][2]; out[i][3] = 255;
      }
      return;
    }
    if (g1 < 0 || g1 > 31) {
      /* H mode (OpenGL ES 3.0+ Spec Table C.6) */
      uint8_t c0[3] = {
          e4((uint32_t)((v >> 59) & 0xF)),
          e4((uint32_t)((((v >> 56) & 7) << 1) | ((v >> 52) & 1))),
          e4((uint32_t)((((v >> 51) & 1) << 3) | ((v >> 47) & 7))),
      };
      uint8_t c1[3] = {
          e4((uint32_t)((v >> 43) & 0xF)),
          e4((uint32_t)((v >> 39) & 0xF)),
          e4((uint32_t)((v >> 35) & 0xF)),
      };
      int dlsb = (((c0[0] << 16) | (c0[1] << 8) | c0[2]) >=
                  ((c1[0] << 16) | (c1[1] << 8) | c1[2])) ? 1 : 0;
      int di = (int)((((v >> 34) & 1) << 2) | (((v >> 32) & 1) << 1) | dlsb);
      int d = kEtc2Dist[di];
      uint8_t pal[4][3] = {
          { clamp_u8(c0[0] + d), clamp_u8(c0[1] + d), clamp_u8(c0[2] + d) },
          { clamp_u8(c0[0] - d), clamp_u8(c0[1] - d), clamp_u8(c0[2] - d) },
          { clamp_u8(c1[0] + d), clamp_u8(c1[1] + d), clamp_u8(c1[2] + d) },
          { clamp_u8(c1[0] - d), clamp_u8(c1[1] - d), clamp_u8(c1[2] - d) },
      };
      for (int i = 0; i < 16; i++) {
        int idx = (((pix >> (16 + i)) & 1) << 1) | ((pix >> i) & 1);
        out[i][0] = pal[idx][0]; out[i][1] = pal[idx][1]; out[i][2] = pal[idx][2]; out[i][3] = 255;
      }
      return;
    }
    if (b1 < 0 || b1 > 31) {
      /* Planar mode (OpenGL ES 3.0+ Spec Table C.7) */
      int ro = (int)((v >> 57) & 0x3F);
      int go = (int)((((v >> 56) & 1) << 6) | ((v >> 49) & 0x3F));
      int bo = (int)((((v >> 48) & 1) << 5) | (((v >> 43) & 3) << 3) | ((v >> 39) & 7));
      int rh = (int)((((v >> 34) & 0x1F) << 1) | ((v >> 32) & 1));
      int gh = (int)((v >> 25) & 0x7F);
      int bh = (int)((v >> 19) & 0x3F);
      int rv = (int)((v >> 13) & 0x3F);
      int gv = (int)((v >> 6) & 0x7F);
      int bv = (int)(v & 0x3F);
      int R0 = e6(ro), G0 = e7(go), B0 = e6(bo);
      int RH = e6(rh), GH = e7(gh), BH = e6(bh);
      int RV = e6(rv), GV = e7(gv), BV = e6(bv);
      for (int x = 0; x < 4; x++) {
        for (int y = 0; y < 4; y++) {
          int i = x * 4 + y;
          out[i][0] = clamp_u8((x * (RH - R0) + y * (RV - R0) + 4 * R0 + 2) >> 2);
          out[i][1] = clamp_u8((x * (GH - G0) + y * (GV - G0) + 4 * G0 + 2) >> 2);
          out[i][2] = clamp_u8((x * (BH - B0) + y * (BV - B0) + 4 * B0 + 2) >> 2);
          out[i][3] = 255;
        }
      }
      return;
    }

    int base[2][3] = {
        { e5(r0), e5(g0), e5(b0) },
        { e5(r1), e5(g1), e5(b1) },
    };
    int tbl[2] = { (b[3] >> 5) & 7, (b[3] >> 2) & 7 };
    for (int i = 0; i < 16; i++) {
      int x = i >> 2, y = i & 3;
      int sub = flip ? (y >= 2) : (x >= 2);
      int lsb = (pix >> i) & 1;
      int msb = (pix >> (16 + i)) & 1;
      int pidx = (msb << 1) | lsb;
      int mod = kEtc1Mod[tbl[sub]][pidx == 0 ? 0 : pidx == 1 ? 1 : pidx == 2 ? 2 : 3];
      out[i][0] = clamp_u8(base[sub][0] + mod);
      out[i][1] = clamp_u8(base[sub][1] + mod);
      out[i][2] = clamp_u8(base[sub][2] + mod);
      out[i][3] = 255;
    }
  } else {
    int base[2][3] = {
        { e4(b[0] >> 4), e4(b[1] >> 4), e4(b[2] >> 4) },
        { e4(b[0] & 0xF), e4(b[1] & 0xF), e4(b[2] & 0xF) },
    };
    int tbl[2] = { (b[3] >> 5) & 7, (b[3] >> 2) & 7 };
    for (int i = 0; i < 16; i++) {
      int x = i >> 2, y = i & 3;
      int sub = flip ? (y >= 2) : (x >= 2);
      int lsb = (pix >> i) & 1;
      int msb = (pix >> (16 + i)) & 1;
      int pidx = (msb << 1) | lsb;
      int mod = kEtc1Mod[tbl[sub]][pidx];
      out[i][0] = clamp_u8(base[sub][0] + mod);
      out[i][1] = clamp_u8(base[sub][1] + mod);
      out[i][2] = clamp_u8(base[sub][2] + mod);
      out[i][3] = 255;
    }
  }
}

static void decode_eac_alpha_block(const uint8_t b[8], uint8_t out[16][4]) {
  int base = b[0];
  int mult = b[1] >> 4;
  int tbl  = b[1] & 0xF;
  uint64_t idxs = ((uint64_t)b[2] << 40) | ((uint64_t)b[3] << 32) |
                  ((uint64_t)b[4] << 24) | ((uint64_t)b[5] << 16) |
                  ((uint64_t)b[6] << 8)  | (uint64_t)b[7];
  for (int i = 0; i < 16; i++) {
    int shift = (15 - i) * 3;
    int idx = (int)((idxs >> shift) & 7);
    out[i][3] = clamp_u8(base + kEacMod[tbl][idx] * mult);
  }
}

static void decode_etc2_rgba_rows(int has_alpha, unsigned width, unsigned height,
                                  unsigned bw, unsigned by_start, unsigned by_end,
                                  const uint8_t *src, uint32_t *dst32) {
  size_t bsz = has_alpha ? 16u : 8u;
  uint8_t blk[16][4];
  for (unsigned by = by_start; by < by_end; by++) {
    unsigned py0 = by * 4u;
    int full_y = (py0 + 4u <= height);
    for (unsigned bx = 0; bx < bw; bx++) {
      const uint8_t *p = src + ((size_t)by * bw + bx) * bsz;
      if (has_alpha) {
        decode_etc2_rgb_block(p + 8, blk);
        decode_eac_alpha_block(p, blk);
      } else {
        decode_etc2_rgb_block(p, blk);
      }
      unsigned px0 = bx * 4u;
      if (full_y && px0 + 4u <= width) {
        uint32_t *r0 = dst32 + (size_t)py0 * width + px0;
        for (unsigned y = 0; y < 4u; y++) {
          uint32_t *row = r0 + (size_t)y * width;
          const uint8_t *c0 = blk[0u * 4u + y];
          const uint8_t *c1 = blk[1u * 4u + y];
          const uint8_t *c2 = blk[2u * 4u + y];
          const uint8_t *c3 = blk[3u * 4u + y];
          row[0] = (uint32_t)c0[0] | ((uint32_t)c0[1] << 8) | ((uint32_t)c0[2] << 16) | ((uint32_t)c0[3] << 24);
          row[1] = (uint32_t)c1[0] | ((uint32_t)c1[1] << 8) | ((uint32_t)c1[2] << 16) | ((uint32_t)c1[3] << 24);
          row[2] = (uint32_t)c2[0] | ((uint32_t)c2[1] << 8) | ((uint32_t)c2[2] << 16) | ((uint32_t)c2[3] << 24);
          row[3] = (uint32_t)c3[0] | ((uint32_t)c3[1] << 8) | ((uint32_t)c3[2] << 16) | ((uint32_t)c3[3] << 24);
        }
      } else {
        for (unsigned y = 0; y < 4u; y++) {
          unsigned py = py0 + y;
          if (py >= height) break;
          uint32_t *row = dst32 + (size_t)py * width + px0;
          for (unsigned x = 0; x < 4u; x++) {
            if (px0 + x >= width) break;
            const uint8_t *c = blk[x * 4u + y];
            row[x] = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) | ((uint32_t)c[3] << 24);
          }
        }
      }
    }
  }
}

static void decode_etc2_rgb565_rows(unsigned width, unsigned height,
                                    unsigned bw, unsigned by_start, unsigned by_end,
                                    const uint8_t *src, uint16_t *dst_565) {
  uint8_t blk[16][4];
  for (unsigned by = by_start; by < by_end; by++) {
    unsigned py0 = by * 4u;
    int full_y = (py0 + 4u <= height);
    for (unsigned bx = 0; bx < bw; bx++) {
      const uint8_t *p = src + ((size_t)by * bw + bx) * 8u;
      decode_etc2_rgb_block(p, blk);
      unsigned px0 = bx * 4u;
      if (full_y && px0 + 4u <= width) {
        uint16_t *r0 = dst_565 + (size_t)py0 * width + px0;
        for (unsigned y = 0; y < 4u; y++) {
          uint16_t *row = r0 + (size_t)y * width;
          const uint8_t *c0 = blk[0u * 4u + y];
          const uint8_t *c1 = blk[1u * 4u + y];
          const uint8_t *c2 = blk[2u * 4u + y];
          const uint8_t *c3 = blk[3u * 4u + y];
          row[0] = (uint16_t)((((uint32_t)c0[0] >> 3) << 11) | (((uint32_t)c0[1] >> 2) << 5) | ((uint32_t)c0[2] >> 3));
          row[1] = (uint16_t)((((uint32_t)c1[0] >> 3) << 11) | (((uint32_t)c1[1] >> 2) << 5) | ((uint32_t)c1[2] >> 3));
          row[2] = (uint16_t)((((uint32_t)c2[0] >> 3) << 11) | (((uint32_t)c2[1] >> 2) << 5) | ((uint32_t)c2[2] >> 3));
          row[3] = (uint16_t)((((uint32_t)c3[0] >> 3) << 11) | (((uint32_t)c3[1] >> 2) << 5) | ((uint32_t)c3[2] >> 3));
        }
      } else {
        for (unsigned y = 0; y < 4u; y++) {
          unsigned py = py0 + y;
          if (py >= height) break;
          uint16_t *row = dst_565 + (size_t)py * width + px0;
          for (unsigned x = 0; x < 4u; x++) {
            if (px0 + x >= width) break;
            const uint8_t *c = blk[x * 4u + y];
            row[x] = (uint16_t)((((uint32_t)c[0] >> 3) << 11) | (((uint32_t)c[1] >> 2) << 5) | ((uint32_t)c[2] >> 3));
          }
        }
      }
    }
  }
}

#ifdef __SWITCH__
#define ETC2_NUM_WORKERS 2
#define ETC2_ROW_CHUNK   8u

typedef struct {
  volatile uint32_t gen;
  int mode; /* 0=rgba, 1=rgb565 */
  int has_alpha;
  unsigned width;
  unsigned height;
  unsigned bw;
  unsigned bh;
  const uint8_t *src;
  void *dst;
  volatile unsigned next_by;
  volatile int workers_remaining;
} Etc2Job;

static Mutex   s_etc2_api_mtx;
static Mutex   s_etc2_mtx;
static CondVar s_etc2_cv_work;
static CondVar s_etc2_cv_done;
static Etc2Job s_etc2_job;
static Thread  s_etc2_threads[ETC2_NUM_WORKERS];
static int     s_etc2_pool_started = 0;
static int     s_etc2_pool_count = 0;

static void etc2_process_chunks(const Etc2Job *j) {
  for (;;) {
    unsigned by0 = __atomic_fetch_add(&s_etc2_job.next_by, ETC2_ROW_CHUNK, __ATOMIC_RELAXED);
    if (by0 >= j->bh) break;
    unsigned by1 = by0 + ETC2_ROW_CHUNK;
    if (by1 > j->bh) by1 = j->bh;
    if (j->mode == 1) {
      decode_etc2_rgb565_rows(j->width, j->height, j->bw, by0, by1, j->src, (uint16_t *)j->dst);
    } else {
      decode_etc2_rgba_rows(j->has_alpha, j->width, j->height, j->bw, by0, by1, j->src, (uint32_t *)j->dst);
    }
  }
}

static void etc2_worker_fn(void *arg) {
  (void)arg;
  uint32_t seen_gen = 0;
  for (;;) {
    mutexLock(&s_etc2_mtx);
    while (s_etc2_job.gen == seen_gen) {
      condvarWait(&s_etc2_cv_work, &s_etc2_mtx);
    }
    seen_gen = s_etc2_job.gen;
    Etc2Job local = s_etc2_job;
    mutexUnlock(&s_etc2_mtx);

    etc2_process_chunks(&local);
    __asm__ volatile("dsb sy" ::: "memory");

    mutexLock(&s_etc2_mtx);
    s_etc2_job.workers_remaining--;
    if (s_etc2_job.workers_remaining <= 0) {
      condvarWakeOne(&s_etc2_cv_done);
    }
    mutexUnlock(&s_etc2_mtx);
  }
}

static int etc2_ensure_pool(void) {
  if (s_etc2_pool_started) return s_etc2_pool_count;
  s_etc2_pool_started = 1;
  condvarInit(&s_etc2_cv_work);
  condvarInit(&s_etc2_cv_done);
  int created = 0;
  for (int i = 0; i < ETC2_NUM_WORKERS; i++) {
    if (R_SUCCEEDED(threadCreate(&s_etc2_threads[created], etc2_worker_fn, NULL, NULL,
                                 32768, 0x2B, -2))) {
      if (R_SUCCEEDED(threadStart(&s_etc2_threads[created]))) {
        created++;
      } else {
        threadClose(&s_etc2_threads[created]);
      }
    }
  }
  s_etc2_pool_count = created;
  return created;
}

static void etc2_dispatch_parallel(int mode, int has_alpha, unsigned width, unsigned height,
                                   unsigned bw, unsigned bh, const uint8_t *src, void *dst) {
  if (bh < 16u || (size_t)bw * (size_t)bh < 256u) {
    if (mode == 1) decode_etc2_rgb565_rows(width, height, bw, 0, bh, src, (uint16_t *)dst);
    else decode_etc2_rgba_rows(has_alpha, width, height, bw, 0, bh, src, (uint32_t *)dst);
    return;
  }
  mutexLock(&s_etc2_api_mtx);
  int nw = etc2_ensure_pool();
  if (nw <= 0) {
    mutexUnlock(&s_etc2_api_mtx);
    if (mode == 1) decode_etc2_rgb565_rows(width, height, bw, 0, bh, src, (uint16_t *)dst);
    else decode_etc2_rgba_rows(has_alpha, width, height, bw, 0, bh, src, (uint32_t *)dst);
    return;
  }
  mutexLock(&s_etc2_mtx);
  s_etc2_job.mode = mode;
  s_etc2_job.has_alpha = has_alpha;
  s_etc2_job.width = width;
  s_etc2_job.height = height;
  s_etc2_job.bw = bw;
  s_etc2_job.bh = bh;
  s_etc2_job.src = src;
  s_etc2_job.dst = dst;
  s_etc2_job.next_by = 0;
  s_etc2_job.workers_remaining = nw;
  __atomic_store_n(&s_etc2_job.gen, s_etc2_job.gen + 1u, __ATOMIC_RELEASE);
  condvarWakeAll(&s_etc2_cv_work);
  Etc2Job local = s_etc2_job;
  mutexUnlock(&s_etc2_mtx);

  etc2_process_chunks(&local);
  __asm__ volatile("dsb sy" ::: "memory");

  mutexLock(&s_etc2_mtx);
  while (s_etc2_job.workers_remaining > 0) {
    condvarWait(&s_etc2_cv_done, &s_etc2_mtx);
  }
  mutexUnlock(&s_etc2_mtx);
  mutexUnlock(&s_etc2_api_mtx);
}
#endif

int mb_etc2_decode_gl(unsigned gl_fmt, unsigned width, unsigned height,
                      const uint8_t *src, size_t src_size, uint8_t *dst_rgba) {
  if (!src || !dst_rgba || width == 0 || height == 0) return 0;
  int has_alpha = (gl_fmt == GL_COMPRESSED_RGBA8_ETC2_EAC ||
                   gl_fmt == GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC);
  if (!has_alpha && gl_fmt != 0x8D64 /* GL_ETC1_RGB8_OES */ &&
      gl_fmt != GL_COMPRESSED_RGB8_ETC2 && gl_fmt != GL_COMPRESSED_SRGB8_ETC2 &&
      gl_fmt != 0x9276 /* GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2 */ &&
      gl_fmt != 0x9277 /* GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2 */) {
    return 0;
  }

  unsigned bw = (width + 3u) >> 2;
  unsigned bh = (height + 3u) >> 2;
  size_t bsz = has_alpha ? 16u : 8u;
  if (src_size < (size_t)bw * bh * bsz) return 0;

#ifdef __SWITCH__
  etc2_dispatch_parallel(0, has_alpha, width, height, bw, bh, src, dst_rgba);
#else
  decode_etc2_rgba_rows(has_alpha, width, height, bw, 0, bh, src, (uint32_t *)dst_rgba);
#endif
  return 1;
}

int mb_etc2_decode_rgb565_gl(unsigned gl_fmt, unsigned width, unsigned height,
                             const uint8_t *src, size_t src_size, uint16_t *dst_565) {
  if (!src || !dst_565 || width == 0 || height == 0) return 0;
  if (gl_fmt != 0x8D64 /* GL_ETC1_RGB8_OES */ && gl_fmt != GL_COMPRESSED_RGB8_ETC2) {
    return 0;
  }

  unsigned bw = (width + 3u) >> 2;
  unsigned bh = (height + 3u) >> 2;
  if (src_size < (size_t)bw * bh * 8u) return 0;

#ifdef __SWITCH__
  etc2_dispatch_parallel(1, 0, width, height, bw, bh, src, dst_565);
#else
  decode_etc2_rgb565_rows(width, height, bw, 0, bh, src, dst_565);
#endif
  return 1;
}
