/* Honkai Impact 3rd v7.0 Offline -- Nintendo Switch Port (100% Native deko3d)
 * Author: Bánh Mì | Version: 1.0
 * Milestone 2: 4s startup.png splash + Debug/Crash/Perf Logger + deko3d smoke loop */
#include "bh3_server70.h"
#include "bh3_unity_boot.h"
#include "hf_config.h"
#include "hf_crash_handler.h"
#include "hf_hud.h"
#include "hf_log.h"
#include "hf_perf.h"
#include "hf_root.h"
#include "hf_startup.h"
#include "nx_clocks.h"
#include "dkgles3/dk_api.h"
#include "libc_shim.h"

#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

int screen_width  = 1280;
int screen_height = 720;
volatile int g_bh3_ls_active = 0;

void fatal_error(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  hf_log_printf("[FATAL] %s\n", buf);
  hf_log_flush_all();
  abort();
}

static void bh3_mkdir_p(const char *path) {
  char tmp[640];
  snprintf(tmp, sizeof(tmp), "%s", path);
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
  mkdir(tmp, 0755);
}

static int bh3_merge_dir_rename(const char *src_rel, const char *dst_rel, int overwrite_dst) {
  char src[640], dst[640];
  if (hf_root_path(src, sizeof(src), src_rel) != 0) return 0;
  if (hf_root_path(dst, sizeof(dst), dst_rel) != 0) return 0;
  struct stat st;
  if (stat(src, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;

  /* Ensure parent of dst exists */
  char parent[640];
  snprintf(parent, sizeof(parent), "%s", dst);
  char *sl = strrchr(parent, '/');
  if (sl) {
    *sl = '\0';
    bh3_mkdir_p(parent);
  }

  struct stat dst_st;
  if (stat(dst, &dst_st) != 0) {
    if (rename(src, dst) == 0) {
      hf_log_printf("[migrate] renamed dir %s -> %s\n", src_rel, dst_rel);
      return 1;
    }
    bh3_mkdir_p(dst);
  }

  DIR *dp = opendir(src);
  if (!dp) return 0;
  int moved = 0;
  struct dirent *de;
  while ((de = readdir(dp)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
    char sp[900], dp_path[900];
    snprintf(sp, sizeof(sp), "%s/%s", src, de->d_name);
    snprintf(dp_path, sizeof(dp_path), "%s/%s", dst, de->d_name);
    struct stat est;
    if (!overwrite_dst && stat(dp_path, &est) == 0) continue;
    if (overwrite_dst) remove(dp_path);
    if (rename(sp, dp_path) == 0) moved++;
  }
  closedir(dp);
  if (moved > 0) {
    hf_log_printf("[migrate] merged %d entries %s -> %s\n", moved, src_rel, dst_rel);
  }
  return moved;
}

static void bh3_migrate_legacy_resources(void) {
  int total = 0;
  total += bh3_merge_dir_rename("resources/Data/data", "files/Data/data", 0);
  total += bh3_merge_dir_rename("resources/StreamingAsb/android", "files/StreamingAsb/android", 0);
  total += bh3_merge_dir_rename("resources/assets/Audio/GeneratedSoundBanks/Android",
                                "files/assets/Audio/GeneratedSoundBanks/Android", 0);
  total += bh3_merge_dir_rename("resources/assets/Video", "files/assets/Video", 0);
  if (total > 0) hf_log_flush_all();
}

static void init_logs_dirs(void) {
  char p[640];
  if (hf_root_path(p, sizeof(p), "logs") == 0) mkdir(p, 0777);
  if (hf_root_path(p, sizeof(p), "logs/shaders") == 0) mkdir(p, 0777);
  if (hf_root_path(p, sizeof(p), "logs/dumped_shaders") == 0) mkdir(p, 0777);
  if (hf_root_path(p, sizeof(p), "save") == 0) mkdir(p, 0777);
}

typedef struct {
  int   id;
  float x;
  float y;
} Bh3Pt;

typedef struct {
  u64   time_ms;
  float x;
  float y;
  u64   hold_ms;
  int   state; /* 0=pending, 1=down, 2=done */
} Bh3AutoTap;

static Bh3AutoTap g_auto_taps[32];
static int g_auto_tap_cnt = 0;
static int g_auto_tap_loaded = 0;

static void bh3_auto_tap_load_once(void) {
  if (g_auto_tap_loaded) return;
  g_auto_tap_loaded = 1;
  char path[640];
  if (hf_root_path(path, sizeof(path), "files/auto_tap.txt") != 0) return;
  FILE *fp = fopen(path, "r");
  if (!fp) return;
  char line[256];
  while (fgets(line, sizeof(line), fp) && g_auto_tap_cnt < 32) {
    if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
    unsigned long long t = 0, hold = 120;
    float x = 0, y = 0;
    int n = sscanf(line, "%llu %f %f %llu", &t, &x, &y, &hold);
    if (n >= 3) {
      g_auto_taps[g_auto_tap_cnt].time_ms = (u64)t;
      g_auto_taps[g_auto_tap_cnt].x = x;
      g_auto_taps[g_auto_tap_cnt].y = y;
      g_auto_taps[g_auto_tap_cnt].hold_ms = (n >= 4 && hold > 0) ? (u64)hold : 120;
      g_auto_taps[g_auto_tap_cnt].state = 0;
      g_auto_tap_cnt++;
    }
  }
  fclose(fp);
  if (g_auto_tap_cnt > 0) {
    hf_log_printf("[input/auto] Loaded %d scheduled taps from %s\n", g_auto_tap_cnt, path);
    hf_log_flush_all();
  }
}

static void bh3_emit_touch_diff(const Bh3Pt *prev, int prev_cnt, const Bh3Pt *cur, int cur_cnt) {
  /* Build working array starting with prev */
  int ids[10];
  float xs[10], ys[10];
  int wc = prev_cnt;
  if (wc > 10) wc = 10;
  for (int i = 0; i < wc; i++) {
    ids[i] = prev[i].id;
    xs[i] = prev[i].x;
    ys[i] = prev[i].y;
  }

  /* Pointer UP events */
  for (int i = wc - 1; i >= 0; i--) {
    int still = 0;
    for (int j = 0; j < cur_cnt; j++) {
      if (cur[j].id == ids[i]) { still = 1; break; }
    }
    if (!still) {
      int act = (wc == 1) ? 1 : (6 | (i << 8)); /* ACTION_UP / ACTION_POINTER_UP */
      bh3_unity_inject_touch(act, wc, ids, xs, ys);
      for (int k = i; k < wc - 1; k++) {
        ids[k] = ids[k + 1];
        xs[k] = xs[k + 1];
        ys[k] = ys[k + 1];
      }
      wc--;
    }
  }

  /* Pointer DOWN events */
  for (int j = 0; j < cur_cnt && wc < 10; j++) {
    int found = 0;
    for (int i = 0; i < wc; i++) {
      if (ids[i] == cur[j].id) { found = 1; break; }
    }
    if (!found) {
      int idx = wc;
      ids[wc] = cur[j].id;
      xs[wc] = cur[j].x;
      ys[wc] = cur[j].y;
      wc++;
      int act = (idx == 0 && wc == 1) ? 0 : (5 | (idx << 8)); /* ACTION_DOWN / ACTION_POINTER_DOWN */
      bh3_unity_inject_touch(act, wc, ids, xs, ys);
    }
  }

  /* Pointer MOVE event if any coordinate changed */
  int moved = 0;
  for (int i = 0; i < wc; i++) {
    for (int j = 0; j < cur_cnt; j++) {
      if (cur[j].id == ids[i]) {
        if (fabsf(cur[j].x - xs[i]) > 0.5f || fabsf(cur[j].y - ys[i]) > 0.5f) {
          xs[i] = cur[j].x;
          ys[i] = cur[j].y;
          moved = 1;
        }
        break;
      }
    }
  }
  if (moved && wc > 0) {
    bh3_unity_inject_touch(2, wc, ids, xs, ys); /* ACTION_MOVE */
  }
}

static void bh3_poll_input(PadState *pad, u64 boot_t0_ticks) {
  static Bh3Pt s_prev[10];
  static int s_prev_cnt = 0;
  static int s_ls_active = 0;
  static int s_rs_active = 0;
  static int s_rs_recenter = 0;
  static float s_cam_x = 640.0f, s_cam_y = 320.0f;

  bh3_auto_tap_load_once();
  u64 now_ms = (u64)(armTicksToNs(armGetSystemTick() - boot_t0_ticks) / 1000000ULL);

  Bh3Pt cur[10];
  int cur_cnt = 0;

  /* 1) Real Switch 10-point Touchscreen */
  HidTouchScreenState ts = {0};
  if (hidGetTouchScreenStates(&ts, 1)) {
    for (int i = 0; i < ts.count && cur_cnt < 10; i++) {
      cur[cur_cnt].id = (int)ts.touches[i].finger_id;
      cur[cur_cnt].x = (float)ts.touches[i].x;
      cur[cur_cnt].y = (float)ts.touches[i].y;
      cur_cnt++;
    }
  }

  /* 2) Switch Gamepad combat touch bindings */
  u64 kheld = padGetButtons(pad);
  /* Left Stick (id=10): 2-phase anchored touch at (155, 565) r=85 with circular
   * radial deadzone so movement directions match 360 deg analog input accurately. */
  HidAnalogStickState ls = padGetStickPos(pad, 0);
  float lx = (float)ls.x / 32767.0f;
  float ly = (float)ls.y / 32767.0f;
  float mag = sqrtf(lx * lx + ly * ly);
  if (mag > 0.14f && cur_cnt < 10) {
    float norm = (mag - 0.14f) / 0.86f;
    if (norm > 1.0f) norm = 1.0f;
    float nx = (lx / mag) * norm;
    float ny = (ly / mag) * norm;
    cur[cur_cnt].id = 10;
    if (!s_ls_active) {
      s_ls_active = 1;
      cur[cur_cnt].x = 155.0f;
      cur[cur_cnt].y = 565.0f;
    } else {
      cur[cur_cnt].x = 155.0f + nx * 85.0f;
      cur[cur_cnt].y = 565.0f - ny * 85.0f;
    }
    cur_cnt++;
  } else {
    s_ls_active = 0;
  }
  g_bh3_ls_active = s_ls_active;

  /* Right Stick (id=16): 2-phase continuous camera drag in safe center region
   * (400..880 x 140..480) with 1-frame release+recenter for infinite 360 deg pan. */
  HidAnalogStickState rs = padGetStickPos(pad, 1);
  float rx = (float)rs.x / 32767.0f;
  float ry = (float)rs.y / 32767.0f;
  if (s_rs_recenter > 0) {
    s_rs_recenter--;
    s_rs_active = 0;
  } else if ((fabsf(rx) > 0.16f || fabsf(ry) > 0.16f) && cur_cnt < 10) {
    float rmag = sqrtf(rx * rx + ry * ry);
    float scale = (rmag > 0.16f) ? ((rmag - 0.16f) / 0.84f) : 0.0f;
    if (scale > 1.0f) scale = 1.0f;
    float dx = (rx / rmag) * scale;
    float dy = (ry / rmag) * scale;
    if (!s_rs_active) {
      s_rs_active = 1;
      s_cam_x = 640.0f;
      s_cam_y = 320.0f;
      cur[cur_cnt++] = (Bh3Pt){ 16, s_cam_x, s_cam_y };
    } else {
      s_cam_x += dx * 16.0f;
      s_cam_y -= dy * 10.0f;
      if (s_cam_x < 400.0f || s_cam_x > 880.0f || s_cam_y < 140.0f || s_cam_y > 480.0f) {
        s_rs_recenter = 1;
        s_rs_active = 0;
      } else {
        cur[cur_cnt++] = (Bh3Pt){ 16, s_cam_x, s_cam_y };
      }
    }
  } else {
    s_rs_active = 0;
  }
  if ((kheld & HidNpadButton_A) && cur_cnt < 10) {
    cur[cur_cnt++] = (Bh3Pt){ 11, 1135.0f, 585.0f };
  }
  if ((kheld & HidNpadButton_B) && cur_cnt < 10) {
    cur[cur_cnt++] = (Bh3Pt){ 12, 1015.0f, 625.0f };
  }
  if ((kheld & HidNpadButton_X) && cur_cnt < 10) {
    cur[cur_cnt++] = (Bh3Pt){ 13, 1055.0f, 480.0f };
  }
  if ((kheld & HidNpadButton_Y) && cur_cnt < 10) {
    cur[cur_cnt++] = (Bh3Pt){ 14, 1160.0f, 460.0f };
  }
  if ((kheld & HidNpadButton_L) && cur_cnt < 10) {
    cur[cur_cnt++] = (Bh3Pt){ 15, 1200.0f, 225.0f };
  } else if ((kheld & HidNpadButton_R) && cur_cnt < 10) {
    cur[cur_cnt++] = (Bh3Pt){ 15, 1200.0f, 325.0f };
  }

  /* 3) Optional automated test tap driver (files/auto_tap.txt) */
  for (int i = 0; i < g_auto_tap_cnt; i++) {
    Bh3AutoTap *t = &g_auto_taps[i];
    if (t->state == 0 && now_ms >= t->time_ms) {
      t->state = 1;
      hf_log_printf("[input/auto] tap #%d DOWN at (%.0f, %.0f) t=%llums\n",
                    i, t->x, t->y, (unsigned long long)now_ms);
      hf_log_flush_all();
    }
    if (t->state == 1) {
      if (now_ms >= t->time_ms + t->hold_ms) {
        t->state = 2;
        hf_log_printf("[input/auto] tap #%d UP at (%.0f, %.0f) t=%llums\n",
                      i, t->x, t->y, (unsigned long long)now_ms);
        hf_log_flush_all();
      } else if (cur_cnt < 10) {
        cur[cur_cnt++] = (Bh3Pt){ 20 + i, t->x, t->y };
      }
    }
  }

  if (cur_cnt > 0 || s_prev_cnt > 0) {
    bh3_emit_touch_diff(s_prev, s_prev_cnt, cur, cur_cnt);
    for (int i = 0; i < cur_cnt; i++) s_prev[i] = cur[i];
    s_prev_cnt = cur_cnt;
  }
}

static void run_deko3d_smoke_loop(void) {
  const int fb_w = 1280;
  const int fb_h = 720;

  EGLDisplay dpy = dk_eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint maj = 0, min = 0;
  if (!dk_eglInitialize(dpy, &maj, &min)) {
    hf_log_printf("[main] FATAL: dk_eglInitialize failed\n");
    return;
  }

  static const EGLint cfg_attr[] = {
      EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
      EGL_RED_SIZE, 8,
      EGL_GREEN_SIZE, 8,
      EGL_BLUE_SIZE, 8,
      EGL_ALPHA_SIZE, 8,
      EGL_DEPTH_SIZE, 24,
      EGL_STENCIL_SIZE, 8,
      EGL_NONE
  };
  EGLConfig cfg = NULL;
  EGLint ncfg = 0;
  if (!dk_eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg <= 0) {
    hf_log_printf("[main] FATAL: dk_eglChooseConfig failed (ncfg=%d)\n", (int)ncfg);
    return;
  }

  NWindow *win = nwindowGetDefault();
  EGLSurface sfc = dk_eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)win, NULL);
  static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
  EGLContext ctx = dk_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
  if (!dk_eglMakeCurrent(dpy, sfc, sfc, ctx)) {
    hf_log_printf("[main] FATAL: dk_eglMakeCurrent failed\n");
    return;
  }
  dk_eglSwapInterval(dpy, 1);

  const char *renderer = (const char *)dk_glGetString(GL_RENDERER);
  const char *version  = (const char *)dk_glGetString(GL_VERSION);
  hf_log_printf("[deko3d] Ready! EGL=%d.%d GL_RENDERER='%s' GL_VERSION='%s'\n",
                (int)maj, (int)min, renderer ? renderer : "?", version ? version : "?");

  hf_perf_init();
  hf_hud_init(g_hf_cfg.perf_hud);

  /* M3 Bring-up: load libil2cpp.so + libunity.so + companions & call JNI_OnLoad */
  int boot_rc = bh3_unity_preload_and_boot();
  hf_log_printf("[main] bh3_unity_preload_and_boot() rc=%d\n", boot_rc);
  hf_log_flush_all();

  /* M4: start embedded Python 3.11 offline server70 AFTER game .so loading
   * completes (avoids racing g_so_list). Unity takes ~30s before query_dispatch. */
  bh3_server70_start();

  PadState pad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad);
  hidInitializeTouchScreen();

  u32 frame = 0;
  u64 t0 = armGetSystemTick();
#ifdef BH3_PGO_GEN
  extern void __gcov_dump(void);
  u64 last_pgo_dump = t0;
#endif

  while (appletMainLoop()) {
    padUpdate(&pad);
    u64 kdown = padGetButtonsDown(&pad);
    u64 kheld = padGetButtons(&pad);
    if ((kdown & (HidNpadButton_Plus | HidNpadButton_Minus)) &&
        ((kheld & HidNpadButton_Plus) && (kheld & HidNpadButton_Minus))) {
      hf_hud_toggle();
    }
    if ((kdown & HidNpadButton_StickL) && (kheld & HidNpadButton_StickR)) {
      hf_hud_toggle();
    }
    if ((kdown & HidNpadButton_StickR) && (kheld & HidNpadButton_StickL)) {
      hf_hud_toggle();
    }
    if (kdown & HidNpadButton_Plus) {
      /* Allow quick clean exit with Plus during M2 smoke test */
      if (kheld & HidNpadButton_B)
        break;
    }

    if (boot_rc == 0) {
      bh3_poll_input(&pad, t0);
      int cont = bh3_unity_step_frame();
      if (frame == 0 || frame == 60) {
        hf_log_printf("[main] Unity frame #%u cont=%d\n", (unsigned)frame, cont);
      }
      if (!cont) {
        hf_log_printf("[main] Unity frame #%u returned cont=0, exiting loop.\n", (unsigned)frame);
        hf_log_flush_all();
        break;
      }
    } else {
      double t = (double)armTicksToNs(armGetSystemTick() - t0) / 1000000000.0;
      float r = 0.08f + 0.07f * sinf((float)t * 1.1f);
      float g = 0.06f + 0.06f * sinf((float)t * 0.7f + 1.5f);
      float b = 0.18f + 0.12f * sinf((float)t * 0.9f + 3.0f);

      dk_glViewport(0, 0, fb_w, fb_h);
      dk_glClearColor(r, g, b, 1.0f);
      dk_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

      if (hf_hud_is_visible()) {
        hf_hud_draw(fb_w, fb_h);
      }

      dk_eglSwapBuffers(dpy, sfc);
    }

    frame++;
#ifdef BH3_PGO_GEN
    if (frame >= 300) {
      u64 now_pgo = armGetSystemTick();
      if (armTicksToNs(now_pgo - last_pgo_dump) >= 60000000000ULL) {
        last_pgo_dump = now_pgo;
        __gcov_dump();
        hf_log_printf("[pgo] periodic __gcov_dump() complete (frame=%u)\n", (unsigned)frame);
        hf_log_flush_all();
      }
    }
#endif
  }

#ifdef BH3_PGO_GEN
  __gcov_dump();
  hf_log_printf("[pgo] exit __gcov_dump() complete (frame=%u)\n", (unsigned)frame);
  hf_log_flush_all();
#endif
  bh3_unity_shutdown();
  bh3_server70_shutdown();
  hf_perf_shutdown();
  dk_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  dk_eglDestroyContext(dpy, ctx);
  dk_eglDestroySurface(dpy, sfc);
  dk_eglTerminate(dpy);
}

int main(int argc, char **argv) {
  hf_root_init(argc, argv);
  init_logs_dirs();
#ifdef BH3_PGO_GEN
  {
    char pgo_dir[640];
    if (hf_root_path(pgo_dir, sizeof(pgo_dir), "pgo") == 0) {
      bh3_mkdir_p(pgo_dir);
    }
  }
#endif
  hf_config_load();
  hf_log_init();
#ifdef BH3_PGO_GEN
  hf_log_printf("[pgo] PGO=gen active -> dumping .gcda to /switch/Honkai-Impact-3rd-nx/pgo/\n");
#elif defined(BH3_PGO_USE)
  hf_log_printf("[pgo] PGO=use active (profile-guided branch prediction + unroll enabled)\n");
#endif
  bh3_migrate_legacy_resources();

  u64 total_mem = 0;
  svcGetInfo(&total_mem, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
  hf_log_printf("[boot] Honkai Impact 3rd v7.0 Offline (Banh Mi) v1.0 starting...\n");
  hf_log_printf("[boot] Root=%s | TotalMem=%llu MB | AppletType=%d | Clocks=%d\n",
                hf_root_dir(),
                (unsigned long long)(total_mem / (1024u * 1024u)),
                (int)appletGetAppletType(),
                g_hf_cfg.oc_mode);

  nx_clocks_init();
  nx_clocks_set_game_active(1);

  /* M3: map libil2cpp.so + core .so inside smoke loop after splash */
  hf_startup_show(g_hf_cfg.splash_seconds > 0 ? g_hf_cfg.splash_seconds : 4, g_hf_cfg.splash_skip);
  nx_clocks_apply_game();

  run_deko3d_smoke_loop();

  nx_clocks_shutdown();
  hf_log_printf("[boot] Clean exit.\n");
  hf_log_shutdown();
  return 0;
}
