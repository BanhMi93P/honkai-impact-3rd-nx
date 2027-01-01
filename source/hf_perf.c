#include "hf_perf.h"
#include "dkgles3/dk_api.h"
#include "hf_config.h"
#include "hf_log.h"
#include "hf_root.h"
#include "libc_shim.h"
#include "nx_clocks.h"
#include "ue4_jni.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

static FILE       *g_csv = NULL;
static char        g_csv_buf[8192];
static uint32_t    g_csv_rows = 0;
static u64         g_frame_start_tick = 0;
static u64         g_win_start_tick   = 0;
static u64         g_prev_idle_tick[4];
static u64         g_prev_idle_wall[4];
static int         g_have_idle_tick[4];
static uint64_t    g_win_gpu_ns       = 0;
static uint32_t    g_win_frames       = 0;
static uint64_t    g_frame_idx        = 0;
static HfPerfStats g_stats;
static HfIoPerfCounters g_prev_io;
static uint64_t    g_prev_etc2_ticks  = 0;
static uint64_t    g_prev_tex_ticks   = 0;
static uint64_t    g_prev_draw_ticks  = 0;

void hf_perf_record_gpu_ns(uint64_t ns) {
  g_win_gpu_ns += ns;
}

static void sample_mem(uint64_t *used_mb, uint64_t *total_mb) {
  u64 total = 0;
  struct mallinfo mi = mallinfo();
  uint64_t live = (uint64_t)(uint32_t)mi.uordblks;
  if (R_SUCCEEDED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0))) {
    *total_mb = total / (1024u * 1024u);
  } else {
    *total_mb = 0;
  }
  *used_mb = live / (1024u * 1024u);
}

void hf_perf_init(void) {
  memset(&g_stats, 0, sizeof(g_stats));
  g_win_start_tick = armGetSystemTick();
  g_frame_idx = 0;
  g_win_frames = 0;
  hf_io_get_perf_counters(&g_prev_io);
  dkgles_get_spike_ticks(&g_prev_etc2_ticks, &g_prev_tex_ticks, &g_prev_draw_ticks);

  if (g_hf_cfg.perf_csv) {
    char path[640];
    if (hf_root_path(path, sizeof(path), "logs/perf.csv") == 0) {
      g_csv = fopen(path, "wb");
      if (g_csv) {
        setvbuf(g_csv, g_csv_buf, _IOFBF, sizeof(g_csv_buf));
        fprintf(g_csv, "frame,fps,frame_ms,draws,sh_hit,sh_miss,ram_used_mb,ram_total_mb,vram_used_mb,vram_total_mb,cpu_mhz,gpu_mhz,emc_mhz\n");
        fflush(g_csv);
        g_csv_rows = 0;
      }
    }
  }
}

void hf_perf_shutdown(void) {
  if (g_csv) {
    fflush(g_csv);
    fclose(g_csv);
    g_csv = NULL;
  }
}

void hf_perf_begin_frame(void) {
  g_frame_start_tick = armGetSystemTick();
}

void hf_perf_end_frame(uint32_t draws, uint32_t sh_hits, uint32_t sh_misses,
                       uint32_t vram_used_mb, uint32_t vram_total_mb) {
  u64 now = armGetSystemTick();
  double frame_ms = g_frame_start_tick
      ? (double)armTicksToNs(now - g_frame_start_tick) / 1000000.0
      : 0.0;

  g_stats.frame_ms = frame_ms;
  g_stats.draw_calls = draws;
  g_stats.shader_hits = sh_hits;
  g_stats.shader_misses = sh_misses;
  g_stats.vram_used_mb = vram_used_mb;
  g_stats.vram_total_mb = vram_total_mb;
  g_frame_idx++;
  g_win_frames++;

  {
    HfIoPerfCounters cur_io;
    uint64_t cur_etc2 = 0, cur_tex = 0, cur_draw = 0;
    hf_io_get_perf_counters(&cur_io);
    dkgles_get_spike_ticks(&cur_etc2, &cur_tex, &cur_draw);
    if (frame_ms >= 500.0) {
      double io_ms   = (double)armTicksToNs(cur_io.io_ticks - g_prev_io.io_ticks) / 1000000.0;
      double sd_mb   = (double)(cur_io.sd_bytes - g_prev_io.sd_bytes) / (1024.0 * 1024.0);
      double etc2_ms = (double)armTicksToNs(cur_etc2 - g_prev_etc2_ticks) / 1000000.0;
      double tex_ms  = (double)armTicksToNs(cur_tex - g_prev_tex_ticks) / 1000000.0;
      double draw_ms = (double)armTicksToNs(cur_draw - g_prev_draw_ticks) / 1000000.0;
      hf_log_printf("[spike] fr=%llu total=%.1fms io=%.1fms(sd=%.1fMB hit=%llu miss=%llu open=%llu stat=%llu ro=%llu/%llu) etc2=%.1fms tex=%.1fms draw=%.1fms\n",
                    (unsigned long long)g_frame_idx, frame_ms,
                    io_ms, sd_mb,
                    (unsigned long long)(cur_io.pc_hits - g_prev_io.pc_hits),
                    (unsigned long long)(cur_io.pc_misses - g_prev_io.pc_misses),
                    (unsigned long long)(cur_io.opens - g_prev_io.opens),
                    (unsigned long long)(cur_io.stats - g_prev_io.stats),
                    (unsigned long long)(cur_io.ro_attach - g_prev_io.ro_attach),
                    (unsigned long long)(cur_io.ro_bypass - g_prev_io.ro_bypass),
                    etc2_ms, tex_ms, draw_ms);
    }
    g_prev_io = cur_io;
    g_prev_etc2_ticks = cur_etc2;
    g_prev_tex_ticks = cur_tex;
    g_prev_draw_ticks = cur_draw;
  }

  double win_ns = (double)armTicksToNs(now - g_win_start_tick);
  if (win_ns >= 1000000000.0) {
    uint32_t wframes = g_win_frames;
    double win_s = win_ns / 1000000000.0;
    g_stats.fps = (double)wframes / win_s;
    g_win_frames = 0;
    g_win_start_tick = now;

    u32 core = svcGetCurrentProcessorNumber() & 3u;
    u64 idle = 0;
    if (R_SUCCEEDED(svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, (u64)-1))) {
      if (g_have_idle_tick[core] && now > g_prev_idle_wall[core] && idle >= g_prev_idle_tick[core]) {
        u64 dt_core = now - g_prev_idle_wall[core];
        double pct = 100.0 * (1.0 - (double)(idle - g_prev_idle_tick[core]) / (double)dt_core);
        if (pct < 0.0) pct = 0.0;
        if (pct > 100.0) pct = 100.0;
        g_stats.cpu_pct = pct;
      }
      g_prev_idle_tick[core] = idle;
      g_prev_idle_wall[core] = now;
      g_have_idle_tick[core] = 1;
    }

    double gpct = 100.0 * ((double)g_win_gpu_ns / win_ns);
    if (gpct < 0.0) gpct = 0.0;
    if (gpct > 100.0) gpct = 100.0;
    g_stats.gpu_pct = gpct;
    g_stats.gpu_ms = (wframes > 0) ? ((double)g_win_gpu_ns / 1000000.0 / (double)wframes) : 0.0;
    g_win_gpu_ns = 0;

    sample_mem(&g_stats.heap_used_mb, &g_stats.heap_total_mb);
    if (g_stats.heap_used_mb >= 2450u) {
      hf_ue4_notify_low_memory();
    }
    nx_clocks_get_live(&g_stats.cpu_mhz, &g_stats.gpu_mhz, &g_stats.emc_mhz);
    if (nx_clocks_maintain(g_stats.cpu_mhz, g_stats.gpu_mhz)) {
      nx_clocks_get_live(&g_stats.cpu_mhz, &g_stats.gpu_mhz, &g_stats.emc_mhz);
    }

    if (g_csv) {
      fprintf(g_csv, "%llu,%.2f,%.2f,%u,%u,%u,%llu,%llu,%u,%u,%u,%u,%u\n",
              (unsigned long long)g_frame_idx,
              g_stats.fps, g_stats.frame_ms,
              g_stats.draw_calls, g_stats.shader_hits, g_stats.shader_misses,
              (unsigned long long)g_stats.heap_used_mb,
              (unsigned long long)g_stats.heap_total_mb,
              g_stats.vram_used_mb, g_stats.vram_total_mb,
              g_stats.cpu_mhz, g_stats.gpu_mhz, g_stats.emc_mhz);
      g_csv_rows++;
      if ((g_csv_rows % 10u) == 0u) fflush(g_csv);
    }

    uint64_t mm_anon = 0, mm_file = 0, mv_mb = 0;
    hf_mmap_get_stats(&mm_anon, &mm_file, &mv_mb);
    hf_log_printf("[perf] fps=%.1f (%.1f ms) gpu=%.1fms(%.0f%%) cpu=%.0f%% draws=%u sh=%u/%u RAM=%llu/%lluMB VRAM=%u/%uMB mm=%llu/%lluM mv=%lluM clk=%u/%u/%uMHz\n",
                  g_stats.fps, g_stats.frame_ms,
                  g_stats.gpu_ms, g_stats.gpu_pct, g_stats.cpu_pct,
                  g_stats.draw_calls, g_stats.shader_hits, g_stats.shader_misses,
                  (unsigned long long)g_stats.heap_used_mb,
                  (unsigned long long)g_stats.heap_total_mb,
                  g_stats.vram_used_mb, g_stats.vram_total_mb,
                  (unsigned long long)mm_anon,
                  (unsigned long long)mm_file,
                  (unsigned long long)mv_mb,
                  g_stats.cpu_mhz, g_stats.gpu_mhz, g_stats.emc_mhz);
    static uint32_t s_dk_perf_sec = 0;
    s_dk_perf_sec++;
    if ((s_dk_perf_sec % 5u) == 0u) {
      dkgles_perf_log_and_reset(g_stats.fps, g_stats.frame_ms);
      uint32_t gc_runs = 0, gc_defers = 0, gc_parked = 0, gc_untr = 0, gc_ms_x10 = 0;
      hf_gc_get_stats(&gc_runs, &gc_defers, &gc_parked, &gc_untr, &gc_ms_x10);
      if (gc_runs > 0 || gc_defers > 0) {
        hf_log_printf("[gc/stats] runs=%u defers=%u parked=%u untr=%u last=%.1fms\n",
                      gc_runs, gc_defers, gc_parked, gc_untr, (double)gc_ms_x10 / 10.0);
      }
    }
  }
}

const HfPerfStats *hf_perf_latest(void) {
  return &g_stats;
}
