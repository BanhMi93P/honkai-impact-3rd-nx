/* dk_draw.c -- Native Deko3D draw calls, clears, state emission & GL queries. */
#include "dk_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../libc_shim.h"
#include "../sd2_root.h"
#include "../util.h"

static inline void debug_log_commit(void) { /* nd_log_write already flushes */ }

/* ---- Enum mappers ------------------------------------------------------ */
DkBlendOp dkgles_map_blend_op(GLenum e) {
  switch (e) {
    case GL_FUNC_SUBTRACT:         return DkBlendOp_Sub;
    case GL_FUNC_REVERSE_SUBTRACT: return DkBlendOp_RevSub;
    case GL_MIN:                   return DkBlendOp_Min;
    case GL_MAX:                   return DkBlendOp_Max;
    case GL_FUNC_ADD:
    default:                       return DkBlendOp_Add;
  }
}

DkBlendFactor dkgles_map_blend_factor(GLenum e) {
  switch (e) {
    case GL_ZERO:                     return DkBlendFactor_Zero;
    case GL_ONE:                      return DkBlendFactor_One;
    case GL_SRC_COLOR:                return DkBlendFactor_SrcColor;
    case GL_ONE_MINUS_SRC_COLOR:      return DkBlendFactor_InvSrcColor;
    case GL_SRC_ALPHA:                return DkBlendFactor_SrcAlpha;
    case GL_ONE_MINUS_SRC_ALPHA:      return DkBlendFactor_InvSrcAlpha;
    case GL_DST_ALPHA:                return DkBlendFactor_DstAlpha;
    case GL_ONE_MINUS_DST_ALPHA:      return DkBlendFactor_InvDstAlpha;
    case GL_DST_COLOR:                return DkBlendFactor_DstColor;
    case GL_ONE_MINUS_DST_COLOR:      return DkBlendFactor_InvDstColor;
    case GL_SRC_ALPHA_SATURATE:       return DkBlendFactor_SrcAlphaSaturate;
    case GL_CONSTANT_COLOR:           return DkBlendFactor_ConstColor;
    case GL_ONE_MINUS_CONSTANT_COLOR: return DkBlendFactor_InvConstColor;
    case GL_CONSTANT_ALPHA:           return DkBlendFactor_ConstAlpha;
    case GL_ONE_MINUS_CONSTANT_ALPHA: return DkBlendFactor_InvConstAlpha;
    default:                          return DkBlendFactor_One;
  }
}

DkStencilOp dkgles_map_stencil_op(GLenum e) {
  switch (e) {
    case GL_ZERO:      return DkStencilOp_Zero;
    case GL_REPLACE:   return DkStencilOp_Replace;
    case GL_INCR:      return DkStencilOp_Incr;
    case GL_DECR:      return DkStencilOp_Decr;
    case GL_INVERT:    return DkStencilOp_Invert;
    case GL_INCR_WRAP: return DkStencilOp_IncrWrap;
    case GL_DECR_WRAP: return DkStencilOp_DecrWrap;
    case GL_KEEP:
    default:           return DkStencilOp_Keep;
  }
}

static DkPrimitive map_prim(GLenum mode) {
  switch (mode) {
    case GL_POINTS:         return DkPrimitive_Points;
    case GL_LINES:          return DkPrimitive_Lines;
    case GL_LINE_LOOP:      return DkPrimitive_LineLoop;
    case GL_LINE_STRIP:     return DkPrimitive_LineStrip;
    case GL_TRIANGLE_STRIP: return DkPrimitive_TriangleStrip;
    case GL_TRIANGLE_FAN:   return DkPrimitive_TriangleFan;
    case GL_TRIANGLES:
    default:                return DkPrimitive_Triangles;
  }
}

static int gl_type_bytes(GLenum t) {
  switch (t) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE:  return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
    case GL_HALF_FLOAT:
    case 0x8D61 /* GL_HALF_FLOAT_OES */: return 2;
    case GL_INT:
    case GL_UNSIGNED_INT:
    case GL_FLOAT:
    default:                return 4;
  }
}

static DkVtxAttribSize map_vtx_size(GLint comps, GLenum type) {
  if (type == GL_UNSIGNED_INT_2_10_10_10_REV || type == GL_INT_2_10_10_10_REV)
    return DkVtxAttribSize_10_10_10_2;
  int b = gl_type_bytes(type);
  if (b == 1) {
    if (comps == 1) return DkVtxAttribSize_1x8;
    if (comps == 2) return DkVtxAttribSize_2x8;
    if (comps == 3) return DkVtxAttribSize_3x8;
    return DkVtxAttribSize_4x8;
  }
  if (b == 2) {
    if (comps == 1) return DkVtxAttribSize_1x16;
    if (comps == 2) return DkVtxAttribSize_2x16;
    if (comps == 3) return DkVtxAttribSize_3x16;
    return DkVtxAttribSize_4x16;
  }
  if (comps == 1) return DkVtxAttribSize_1x32;
  if (comps == 2) return DkVtxAttribSize_2x32;
  if (comps == 3) return DkVtxAttribSize_3x32;
  return DkVtxAttribSize_4x32;
}

static DkVtxAttribType map_vtx_type(GLenum type, GLboolean norm, int is_int) {
  if (type == GL_FLOAT || type == GL_HALF_FLOAT || type == 0x8D61 /* GL_HALF_FLOAT_OES */)
    return DkVtxAttribType_Float;
  if (is_int) {
    return (type == GL_BYTE || type == GL_SHORT || type == GL_INT || type == GL_INT_2_10_10_10_REV)
             ? DkVtxAttribType_Sint : DkVtxAttribType_Uint;
  }
  if (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT ||
      type == GL_UNSIGNED_INT || type == GL_UNSIGNED_INT_2_10_10_10_REV) {
    return norm ? DkVtxAttribType_Unorm : DkVtxAttribType_Uscaled;
  }
  return norm ? DkVtxAttribType_Snorm : DkVtxAttribType_Sscaled;
}

/* ---- Render target binding --------------------------------------------- */
static int fbo_slot_has_no_alpha(const DkGlContext *ctx, int draw_buf_idx) {
  if (!ctx || ctx->cur_draw_fbo == 0 || ctx->cur_draw_fbo >= DK_MAX_FBOS) return 0;
  const DkGlesFbo *f = &g_dk.fbos[ctx->cur_draw_fbo];
  if (!f->used || draw_buf_idx < 0 || draw_buf_idx >= DK_MAX_MRT) return 0;
  GLenum db = (f->num_draw_bufs > 0)
                ? ((draw_buf_idx < f->num_draw_bufs) ? f->draw_bufs[draw_buf_idx] : GL_NONE)
                : ((draw_buf_idx == 0) ? GL_COLOR_ATTACHMENT0 : GL_NONE);
  if (db < GL_COLOR_ATTACHMENT0 || db >= GL_COLOR_ATTACHMENT0 + DK_MAX_MRT) return 0;
  int att = (int)(db - GL_COLOR_ATTACHMENT0);
  GLuint cid = f->color_id[att];
  if (!cid) return 0;
  GLenum ifmt = 0;
  if (f->color_is_rbo[att]) {
    if (cid >= DK_MAX_RBOS || !g_dk.rbos[cid].has_storage) return 0;
    ifmt = g_dk.rbos[cid].internal_fmt;
  } else {
    if (cid >= DK_MAX_TEXTURES || !g_dk.textures[cid].has_storage) return 0;
    ifmt = g_dk.textures[cid].internal_fmt;
  }
  switch (ifmt) {
    case GL_RGB:
    case GL_RGB8:
    case 0x8C40 /* GL_SRGB */:
    case GL_SRGB8:
    case GL_RGB16F:
    case GL_RGB32F:
      return 1;
    default:
      return 0;
  }
}

void dkgles_flush_rt(void) {
  DkGlContext *ctx = dkgles_cur_ctx();
  dkgles_ensure_frame();
  if (g_dk.rt_bound && g_dk.rt_fbo_bound == ctx->cur_draw_fbo) return;

  const DkImageView *cvs[DK_MAX_MRT] = { NULL, NULL, NULL, NULL };
  DkImageView cv_views[DK_MAX_MRT];
  const DkImageView *dv = NULL;
  DkImageView dv_view;
  uint32_t nc = 0;
  int w = g_dk.fb_w, h = g_dk.fb_h;

  if (ctx->cur_draw_fbo == 0) {
    cvs[0] = g_dk.lsfg_rt_view ? g_dk.lsfg_rt_view : &g_dk.sc_views[g_dk.sc_slot];
    dv = &g_dk.sc_depth_view;
    nc = 1;
  } else if (ctx->cur_draw_fbo < DK_MAX_FBOS && g_dk.fbos[ctx->cur_draw_fbo].used) {
    DkGlesFbo *f = &g_dk.fbos[ctx->cur_draw_fbo];
    int nb = (f->num_draw_bufs > 0) ? f->num_draw_bufs : 1;
    if (nb > DK_MAX_MRT) nb = DK_MAX_MRT;
    for (int i = 0; i < nb; i++) {
      GLenum db = (f->num_draw_bufs > 0) ? f->draw_bufs[i] : GL_COLOR_ATTACHMENT0;
      if (db < GL_COLOR_ATTACHMENT0 || db >= GL_COLOR_ATTACHMENT0 + DK_MAX_MRT) continue;
      int att = (int)(db - GL_COLOR_ATTACHMENT0);
      GLuint cid = f->color_id[att];
      if (!cid) continue;
      if (f->color_is_rbo[att] && cid < DK_MAX_RBOS && g_dk.rbos[cid].has_storage) {
        cvs[nc++] = &g_dk.rbos[cid].dk_view;
        if (nc == 1) { w = g_dk.rbos[cid].width; h = g_dk.rbos[cid].height; }
      } else if (!f->color_is_rbo[att] && cid < DK_MAX_TEXTURES && g_dk.textures[cid].has_storage) {
        DkGlesTexture *ct = &g_dk.textures[cid];
        int lvl = f->color_level[att];
        int layer = f->color_layer[att];
        if (lvl < 0) lvl = 0;
        if (layer < 0) layer = 0;
        if (lvl < 16) {
          ct->uploaded_mip_mask |= (uint16_t)(1u << lvl);
        }
        int is_layered = (ct->target == GL_TEXTURE_CUBE_MAP ||
                          ct->target == GL_TEXTURE_2D_ARRAY ||
                          ct->target == GL_TEXTURE_3D);
        uint32_t nc_idx = nc;
        if (is_layered || lvl > 0 || layer > 0 || ct->dk_view.mipLevelOffset != 0 || ct->dk_view.mipLevelCount != 1) {
          cv_views[nc_idx] = ct->dk_view;
          if (ct->target == GL_TEXTURE_3D) {
            cv_views[nc_idx].type = DkImageType_2DArray;
          }
          cv_views[nc_idx].mipLevelOffset = (uint8_t)lvl;
          cv_views[nc_idx].mipLevelCount = 1;
          cv_views[nc_idx].layerOffset = (uint16_t)layer;
          cv_views[nc_idx].layerCount = 1;
          cvs[nc++] = &cv_views[nc_idx];
        } else {
          cvs[nc++] = &ct->dk_view;
        }
        if (nc == 1) {
          w = ct->width >> lvl; if (w < 1) w = 1;
          h = ct->height >> lvl; if (h < 1) h = 1;
        }
        if (is_layered || lvl > 0 || nc > 1) {
          static int s_rt_diag = 0;
          if (s_rt_diag < 12) {
            s_rt_diag++;
            debugPrintf("[dkgles3/RT] fbo=%u nc=%u tgt=0x%x lv=%d ly=%d %dx%d dk=%d\n",
                        ctx->cur_draw_fbo, nc, ct->target, lvl, layer, w, h, (int)ct->dk_fmt);
          }
        }
      }
    }
    if (f->depth_id > 0) {
      if (f->depth_is_rbo && f->depth_id < DK_MAX_RBOS && g_dk.rbos[f->depth_id].has_storage) {
        dv = &g_dk.rbos[f->depth_id].dk_view;
        if (nc == 0) { w = g_dk.rbos[f->depth_id].width; h = g_dk.rbos[f->depth_id].height; }
      } else if (!f->depth_is_rbo && f->depth_id < DK_MAX_TEXTURES && g_dk.textures[f->depth_id].has_storage) {
        DkGlesTexture *dt = &g_dk.textures[f->depth_id];
        int lvl = f->depth_level;
        int dlayer = f->depth_layer;
        if (lvl < 0) lvl = 0;
        if (dlayer < 0) dlayer = 0;
        if (lvl < 16) dt->uploaded_mip_mask |= (uint16_t)(1u << lvl);
        int is_d_layered = (dt->target == GL_TEXTURE_CUBE_MAP || dt->target == GL_TEXTURE_2D_ARRAY ||
                            dt->target == GL_TEXTURE_3D);
        if (is_d_layered || lvl > 0 || dlayer > 0 || dt->dk_view.mipLevelOffset != 0 || dt->dk_view.mipLevelCount != 1) {
          dv_view = dt->dk_view;
          dv_view.mipLevelOffset = (uint8_t)lvl;
          dv_view.mipLevelCount = 1;
          if (is_d_layered || dlayer > 0) {
            dv_view.layerOffset = (uint16_t)dlayer;
            dv_view.layerCount = 1;
          }
          dv = &dv_view;
        } else {
          dv = &dt->dk_view;
        }
        if (nc == 0) {
          w = dt->width >> lvl; if (w < 1) w = 1;
          h = dt->height >> lvl; if (h < 1) h = 1;
        }
      }
    }
  }

  dkgles_barrier(DkBarrier_Fragments, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache | DkInvalidateFlags_Zcull);
  if (nc > 0) {
    dkCmdBufBindRenderTargets(g_dk.cmdbuf, cvs, nc, dv);
  } else {
    dkCmdBufBindRenderTargets(g_dk.cmdbuf, NULL, 0, dv);
  }
  if (ctx->cur_draw_fbo > 0 && ctx->cur_draw_fbo < DK_MAX_FBOS && g_dk.fbos[ctx->cur_draw_fbo].used) {
    DkGlesFbo *f = &g_dk.fbos[ctx->cur_draw_fbo];
    if (f->num_draw_bufs > 1) {
      int seen_none = 0, sparse = 0;
      for (int i = 0; i < f->num_draw_bufs && i < DK_MAX_MRT; i++) {
        if (f->draw_bufs[i] == GL_NONE) seen_none = 1;
        else if (seen_none) sparse = 1;
      }
      if (sparse) {
        static int s_sparse_log = 0;
        if (s_sparse_log < 8) {
          s_sparse_log++;
          debugPrintf("[dkgles3/DIAG-MRT] sparse draw_bufs fbo=%u nb=%d [0x%x,0x%x,0x%x,0x%x]\n",
                      ctx->cur_draw_fbo, f->num_draw_bufs,
                      (unsigned)f->draw_bufs[0], (unsigned)f->draw_bufs[1],
                      (unsigned)f->draw_bufs[2], (unsigned)f->draw_bufs[3]);
        }
      }
    }
    static GLuint s_logged_fbos[24];
    static int s_logged_fbo_cnt = 0;
    int seen_fbo = 0;
    for (int i = 0; i < s_logged_fbo_cnt; i++) {
      if (s_logged_fbos[i] == ctx->cur_draw_fbo) { seen_fbo = 1; break; }
    }
    if (!seen_fbo && s_logged_fbo_cnt < 24) {
      s_logged_fbos[s_logged_fbo_cnt++] = ctx->cur_draw_fbo;
      GLuint a0 = f->color_id[0], a1 = f->color_id[1], dp = f->depth_id;
      int a0dk = a0 ? (f->color_is_rbo[0] ? (int)g_dk.rbos[a0].dk_fmt : (int)g_dk.textures[a0].dk_fmt) : -1;
      int a1dk = a1 ? (f->color_is_rbo[1] ? (int)g_dk.rbos[a1].dk_fmt : (int)g_dk.textures[a1].dk_fmt) : -1;
      int dpdk = dp ? (f->depth_is_rbo ? (int)g_dk.rbos[dp].dk_fmt : (int)g_dk.textures[dp].dk_fmt) : -1;
      debugPrintf("[dkgles3/HDR-RT] fbo=%u nc=%u att0=%u(dk=%d %dx%d lv=%d ly=%d) att1=%u(dk=%d) depth=%u(dk=%d)\n",
                  ctx->cur_draw_fbo, nc, a0, a0dk, w, h, f->color_level[0], f->color_layer[0],
                  a1, a1dk, dp, dpdk);
    }
  }
  g_dk.rt_bound = 1;
  g_dk.rt_fbo_bound = ctx->cur_draw_fbo;
  g_dk.rt_w = w;
  g_dk.rt_h = h;
  g_dk.state_dirty |= DK_DIRTY_VP | DK_DIRTY_SCISSOR | DK_DIRTY_CWRITE;
  g_dk.perf_fbo_sw++;
}

/* ---- State setters ----------------------------------------------------- */
void dk_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
  if (g_dk.vp_x != x || g_dk.vp_y != y || g_dk.vp_w != w || g_dk.vp_h != h) {
    g_dk.vp_x = x; g_dk.vp_y = y; g_dk.vp_w = w; g_dk.vp_h = h;
    g_dk.state_dirty |= DK_DIRTY_VP;
  }
}
void dk_glDepthRangef(GLfloat n, GLfloat f) {
  if (g_dk.depth_near != n || g_dk.depth_far != f) {
    g_dk.depth_near = n; g_dk.depth_far = f;
    g_dk.state_dirty |= DK_DIRTY_VP;
  }
}
void dk_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
  if (g_dk.sc_x != x || g_dk.sc_y != y || g_dk.sc_w != w || g_dk.sc_h != h) {
    g_dk.sc_x = x; g_dk.sc_y = y; g_dk.sc_w = w; g_dk.sc_h = h;
    g_dk.state_dirty |= DK_DIRTY_SCISSOR;
  }
}
void dk_glEnable(GLenum cap) {
  switch (cap) {
    case GL_CULL_FACE:           if (!g_dk.cull_enable) { g_dk.cull_enable = 1; g_dk.state_dirty |= DK_DIRTY_RASTER; } break;
    case GL_BLEND: {
      int chg = 0;
      for (int i = 0; i < DK_MAX_MRT; i++) {
        if (!g_dk.blend_enable[i]) { g_dk.blend_enable[i] = 1; chg = 1; }
      }
      if (chg) g_dk.state_dirty |= DK_DIRTY_COLOR | DK_DIRTY_BLEND;
      break;
    }
    case GL_DEPTH_TEST:          if (!g_dk.depth_test) { g_dk.depth_test = 1; g_dk.state_dirty |= DK_DIRTY_DEPTH; } break;
    case GL_STENCIL_TEST:        if (!g_dk.stencil_test) { g_dk.stencil_test = 1; g_dk.state_dirty |= DK_DIRTY_DEPTH; } break;
    case GL_SCISSOR_TEST:        if (!g_dk.sc_enable) { g_dk.sc_enable = 1; g_dk.state_dirty |= DK_DIRTY_SCISSOR; } break;
    case GL_POLYGON_OFFSET_FILL: if (!g_dk.poly_offset_fill) { g_dk.poly_offset_fill = 1; g_dk.state_dirty |= DK_DIRTY_RASTER; } break;
    default: {
      static GLenum s_unh_en[16];
      static int s_unh_en_n = 0;
      int seen = 0;
      for (int i = 0; i < s_unh_en_n; i++) { if (s_unh_en[i] == cap) { seen = 1; break; } }
      if (!seen && s_unh_en_n < 16) {
        s_unh_en[s_unh_en_n++] = cap;
        debugPrintf("[dkgles3/CAP] unhandled gl%s(0x%x)\n", "Enable", cap);
      }
      break;
    }
  }
}
void dk_glDisable(GLenum cap) {
  switch (cap) {
    case GL_CULL_FACE:           if (g_dk.cull_enable) { g_dk.cull_enable = 0; g_dk.state_dirty |= DK_DIRTY_RASTER; } break;
    case GL_BLEND: {
      int chg = 0;
      for (int i = 0; i < DK_MAX_MRT; i++) {
        if (g_dk.blend_enable[i]) { g_dk.blend_enable[i] = 0; chg = 1; }
      }
      if (chg) g_dk.state_dirty |= DK_DIRTY_COLOR | DK_DIRTY_BLEND;
      break;
    }
    case GL_DEPTH_TEST:          if (g_dk.depth_test) { g_dk.depth_test = 0; g_dk.state_dirty |= DK_DIRTY_DEPTH; } break;
    case GL_STENCIL_TEST:        if (g_dk.stencil_test) { g_dk.stencil_test = 0; g_dk.state_dirty |= DK_DIRTY_DEPTH; } break;
    case GL_SCISSOR_TEST:        if (g_dk.sc_enable) { g_dk.sc_enable = 0; g_dk.state_dirty |= DK_DIRTY_SCISSOR; } break;
    case GL_POLYGON_OFFSET_FILL: if (g_dk.poly_offset_fill) { g_dk.poly_offset_fill = 0; g_dk.state_dirty |= DK_DIRTY_RASTER; } break;
    default: {
      static GLenum s_unh_dis[16];
      static int s_unh_dis_n = 0;
      int seen = 0;
      for (int i = 0; i < s_unh_dis_n; i++) { if (s_unh_dis[i] == cap) { seen = 1; break; } }
      if (!seen && s_unh_dis_n < 16) {
        s_unh_dis[s_unh_dis_n++] = cap;
        debugPrintf("[dkgles3/CAP] unhandled gl%s(0x%x)\n", "Disable", cap);
      }
      break;
    }
  }
}
GLboolean dk_glIsEnabled(GLenum cap) {
  switch (cap) {
    case GL_CULL_FACE:           return g_dk.cull_enable ? GL_TRUE : GL_FALSE;
    case GL_BLEND:               return g_dk.blend_enable[0] ? GL_TRUE : GL_FALSE;
    case GL_DEPTH_TEST:          return g_dk.depth_test ? GL_TRUE : GL_FALSE;
    case GL_STENCIL_TEST:        return g_dk.stencil_test ? GL_TRUE : GL_FALSE;
    case GL_SCISSOR_TEST:        return g_dk.sc_enable ? GL_TRUE : GL_FALSE;
    case GL_POLYGON_OFFSET_FILL: return g_dk.poly_offset_fill ? GL_TRUE : GL_FALSE;
    default:                     return GL_FALSE;
  }
}
void dk_glCullFace(GLenum mode) {
  if (g_dk.cull_mode != mode) { g_dk.cull_mode = mode; g_dk.state_dirty |= DK_DIRTY_RASTER; }
}
void dk_glFrontFace(GLenum mode) {
  if (g_dk.front_face != mode) { g_dk.front_face = mode; g_dk.state_dirty |= DK_DIRTY_RASTER; }
}
void dk_glPolygonOffset(GLfloat f, GLfloat u) {
  if (g_dk.poly_offset_factor != f || g_dk.poly_offset_units != u) {
    g_dk.poly_offset_factor = f; g_dk.poly_offset_units = u;
    g_dk.state_dirty |= DK_DIRTY_RASTER;
  }
}
void dk_glBlendFunc(GLenum s, GLenum d) {
  int chg = 0;
  for (int i = 0; i < DK_MAX_MRT; i++) {
    if (g_dk.blend_src_rgb[i] != s || g_dk.blend_src_a[i] != s || g_dk.blend_dst_rgb[i] != d || g_dk.blend_dst_a[i] != d) {
      g_dk.blend_src_rgb[i] = g_dk.blend_src_a[i] = s;
      g_dk.blend_dst_rgb[i] = g_dk.blend_dst_a[i] = d;
      chg = 1;
    }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_BLEND;
}
void dk_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
  int chg = 0;
  for (int i = 0; i < DK_MAX_MRT; i++) {
    if (g_dk.blend_src_rgb[i] != sr || g_dk.blend_dst_rgb[i] != dr || g_dk.blend_src_a[i] != sa || g_dk.blend_dst_a[i] != da) {
      g_dk.blend_src_rgb[i] = sr; g_dk.blend_dst_rgb[i] = dr;
      g_dk.blend_src_a[i] = sa; g_dk.blend_dst_a[i] = da;
      chg = 1;
    }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_BLEND;
}
void dk_glBlendEquation(GLenum m) {
  int chg = 0;
  for (int i = 0; i < DK_MAX_MRT; i++) {
    if (g_dk.blend_eq_rgb[i] != m || g_dk.blend_eq_a[i] != m) {
      g_dk.blend_eq_rgb[i] = g_dk.blend_eq_a[i] = m;
      chg = 1;
    }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_BLEND;
}
void dk_glBlendEquationSeparate(GLenum mr, GLenum ma) {
  int chg = 0;
  for (int i = 0; i < DK_MAX_MRT; i++) {
    if (g_dk.blend_eq_rgb[i] != mr || g_dk.blend_eq_a[i] != ma) {
      g_dk.blend_eq_rgb[i] = mr; g_dk.blend_eq_a[i] = ma;
      chg = 1;
    }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_BLEND;
}
void dk_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
  if (g_dk.blend_const[0] != r || g_dk.blend_const[1] != g || g_dk.blend_const[2] != b || g_dk.blend_const[3] != a) {
    g_dk.blend_const[0] = r; g_dk.blend_const[1] = g; g_dk.blend_const[2] = b; g_dk.blend_const[3] = a;
    g_dk.state_dirty |= DK_DIRTY_BLEND;
  }
}
void dk_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
  int chg = 0;
  for (int i = 0; i < DK_MAX_MRT; i++) {
    if (g_dk.color_mask[i][0] != r || g_dk.color_mask[i][1] != g || g_dk.color_mask[i][2] != b || g_dk.color_mask[i][3] != a) {
      g_dk.color_mask[i][0] = r; g_dk.color_mask[i][1] = g; g_dk.color_mask[i][2] = b; g_dk.color_mask[i][3] = a;
      chg = 1;
    }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_CWRITE;
}
void dk_glColorMaski(GLuint buf, GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
  if (buf > 0) {
    static int s_cmi_log = 0;
    if (s_cmi_log < 8) {
      s_cmi_log++;
      debugPrintf("[dkgles3/MRT] glColorMaski(buf=%u %d%d%d%d)\n", buf, (int)r, (int)g, (int)b, (int)a);
    }
  }
  if (buf >= DK_MAX_MRT) return;
  if (g_dk.color_mask[buf][0] != r || g_dk.color_mask[buf][1] != g ||
      g_dk.color_mask[buf][2] != b || g_dk.color_mask[buf][3] != a) {
    g_dk.color_mask[buf][0] = r; g_dk.color_mask[buf][1] = g;
    g_dk.color_mask[buf][2] = b; g_dk.color_mask[buf][3] = a;
    g_dk.state_dirty |= DK_DIRTY_CWRITE;
  }
}
void dk_glEnablei(GLenum cap, GLuint index) {
  if (cap == GL_BLEND) {
    if (index > 0) {
      static int s_ei_log = 0;
      if (s_ei_log < 8) {
        s_ei_log++;
        debugPrintf("[dkgles3/MRT] glEnablei(GL_BLEND, idx=%u)\n", index);
      }
    }
    if (index < DK_MAX_MRT && !g_dk.blend_enable[index]) {
      g_dk.blend_enable[index] = 1;
      g_dk.state_dirty |= DK_DIRTY_COLOR | DK_DIRTY_BLEND;
    }
    return;
  }
  if (index == 0) dk_glEnable(cap);
}
void dk_glDisablei(GLenum cap, GLuint index) {
  if (cap == GL_BLEND) {
    if (index > 0) {
      static int s_di_log = 0;
      if (s_di_log < 8) {
        s_di_log++;
        debugPrintf("[dkgles3/MRT] glDisablei(GL_BLEND, idx=%u)\n", index);
      }
    }
    if (index < DK_MAX_MRT && g_dk.blend_enable[index]) {
      g_dk.blend_enable[index] = 0;
      g_dk.state_dirty |= DK_DIRTY_COLOR | DK_DIRTY_BLEND;
    }
    return;
  }
  if (index == 0) dk_glDisable(cap);
}
GLboolean dk_glIsEnabledi(GLenum cap, GLuint index) {
  if (cap == GL_BLEND) {
    return (index < DK_MAX_MRT && g_dk.blend_enable[index]) ? GL_TRUE : GL_FALSE;
  }
  return (index == 0) ? dk_glIsEnabled(cap) : GL_FALSE;
}
void dk_glBlendFunci(GLuint buf, GLenum src, GLenum dst) {
  dk_glBlendFuncSeparatei(buf, src, dst, src, dst);
}
void dk_glBlendFuncSeparatei(GLuint buf, GLenum sr, GLenum dr, GLenum sa, GLenum da) {
  if (buf > 0) {
    static int s_bfi_log = 0;
    if (s_bfi_log < 8) {
      s_bfi_log++;
      debugPrintf("[dkgles3/MRT] glBlendFuncSeparatei(buf=%u 0x%x/0x%x 0x%x/0x%x)\n", buf, sr, dr, sa, da);
    }
  }
  if (buf >= DK_MAX_MRT) return;
  if (g_dk.blend_src_rgb[buf] != sr || g_dk.blend_dst_rgb[buf] != dr ||
      g_dk.blend_src_a[buf] != sa || g_dk.blend_dst_a[buf] != da) {
    g_dk.blend_src_rgb[buf] = sr; g_dk.blend_dst_rgb[buf] = dr;
    g_dk.blend_src_a[buf] = sa; g_dk.blend_dst_a[buf] = da;
    g_dk.state_dirty |= DK_DIRTY_BLEND;
  }
}
void dk_glBlendEquationi(GLuint buf, GLenum mode) {
  dk_glBlendEquationSeparatei(buf, mode, mode);
}
void dk_glBlendEquationSeparatei(GLuint buf, GLenum mr, GLenum ma) {
  if (buf > 0) {
    static int s_bei_log = 0;
    if (s_bei_log < 8) {
      s_bei_log++;
      debugPrintf("[dkgles3/MRT] glBlendEquationSeparatei(buf=%u 0x%x/0x%x)\n", buf, mr, ma);
    }
  }
  if (buf >= DK_MAX_MRT) return;
  if (g_dk.blend_eq_rgb[buf] != mr || g_dk.blend_eq_a[buf] != ma) {
    g_dk.blend_eq_rgb[buf] = mr; g_dk.blend_eq_a[buf] = ma;
    g_dk.state_dirty |= DK_DIRTY_BLEND;
  }
}
void dk_glDepthFunc(GLenum f) {
  if (g_dk.depth_func != f) { g_dk.depth_func = f; g_dk.state_dirty |= DK_DIRTY_DEPTH; }
}
void dk_glDepthMask(GLboolean f) {
  int w = f ? 1 : 0;
  if (g_dk.depth_write != w) { g_dk.depth_write = w; g_dk.state_dirty |= DK_DIRTY_DEPTH; }
}
void dk_glStencilFunc(GLenum f, GLint r, GLuint m) {
  if (g_dk.st_func_f != f || g_dk.st_func_b != f || g_dk.st_ref_f != r || g_dk.st_ref_b != r || g_dk.st_mask_f != m || g_dk.st_mask_b != m) {
    g_dk.st_func_f = g_dk.st_func_b = f; g_dk.st_ref_f = g_dk.st_ref_b = r; g_dk.st_mask_f = g_dk.st_mask_b = m;
    g_dk.state_dirty |= DK_DIRTY_DEPTH;
  }
}
void dk_glStencilFuncSeparate(GLenum face, GLenum f, GLint r, GLuint m) {
  int chg = 0;
  if (face == GL_FRONT || face == GL_FRONT_AND_BACK) {
    if (g_dk.st_func_f != f || g_dk.st_ref_f != r || g_dk.st_mask_f != m) { g_dk.st_func_f = f; g_dk.st_ref_f = r; g_dk.st_mask_f = m; chg = 1; }
  }
  if (face == GL_BACK || face == GL_FRONT_AND_BACK) {
    if (g_dk.st_func_b != f || g_dk.st_ref_b != r || g_dk.st_mask_b != m) { g_dk.st_func_b = f; g_dk.st_ref_b = r; g_dk.st_mask_b = m; chg = 1; }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_DEPTH;
}
void dk_glStencilMask(GLuint m) {
  if (g_dk.st_wmask_f != m || g_dk.st_wmask_b != m) {
    g_dk.st_wmask_f = g_dk.st_wmask_b = m;
    g_dk.state_dirty |= DK_DIRTY_DEPTH;
  }
}
void dk_glStencilMaskSeparate(GLenum face, GLuint m) {
  int chg = 0;
  if ((face == GL_FRONT || face == GL_FRONT_AND_BACK) && g_dk.st_wmask_f != m) {
    g_dk.st_wmask_f = m; chg = 1;
  }
  if ((face == GL_BACK || face == GL_FRONT_AND_BACK) && g_dk.st_wmask_b != m) {
    g_dk.st_wmask_b = m; chg = 1;
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_DEPTH;
}
void dk_glStencilOp(GLenum sf, GLenum df, GLenum dp) {
  if (g_dk.st_sfail_f != sf || g_dk.st_sfail_b != sf || g_dk.st_dfail_f != df || g_dk.st_dfail_b != df || g_dk.st_dpass_f != dp || g_dk.st_dpass_b != dp) {
    g_dk.st_sfail_f = g_dk.st_sfail_b = sf; g_dk.st_dfail_f = g_dk.st_dfail_b = df; g_dk.st_dpass_f = g_dk.st_dpass_b = dp;
    g_dk.state_dirty |= DK_DIRTY_DEPTH;
  }
}
void dk_glStencilOpSeparate(GLenum face, GLenum sf, GLenum df, GLenum dp) {
  int chg = 0;
  if (face == GL_FRONT || face == GL_FRONT_AND_BACK) {
    if (g_dk.st_sfail_f != sf || g_dk.st_dfail_f != df || g_dk.st_dpass_f != dp) { g_dk.st_sfail_f = sf; g_dk.st_dfail_f = df; g_dk.st_dpass_f = dp; chg = 1; }
  }
  if (face == GL_BACK || face == GL_FRONT_AND_BACK) {
    if (g_dk.st_sfail_b != sf || g_dk.st_dfail_b != df || g_dk.st_dpass_b != dp) { g_dk.st_sfail_b = sf; g_dk.st_dfail_b = df; g_dk.st_dpass_b = dp; chg = 1; }
  }
  if (chg) g_dk.state_dirty |= DK_DIRTY_DEPTH;
}
void dk_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
  g_dk.clear_color[0] = r; g_dk.clear_color[1] = g; g_dk.clear_color[2] = b; g_dk.clear_color[3] = a;
}
void dk_glClearDepthf(GLfloat d) { g_dk.clear_depth = d; }
void dk_glClearStencil(GLint s) { g_dk.clear_stencil = s; }

/* ---- Clears ------------------------------------------------------------ */
static void apply_scissor(void) {
  int x = g_dk.sc_enable ? g_dk.sc_x : 0;
  int y = g_dk.sc_enable ? g_dk.sc_y : 0;
  int w = g_dk.sc_enable ? g_dk.sc_w : g_dk.rt_w;
  int h = g_dk.sc_enable ? g_dk.sc_h : g_dk.rt_h;
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (w < 0) w = 0;
  if (h < 0) h = 0;
  if (x > g_dk.rt_w) { x = g_dk.rt_w; w = 0; }
  if (y > g_dk.rt_h) { y = g_dk.rt_h; h = 0; }
  if (x + w > g_dk.rt_w) w = g_dk.rt_w - x;
  if (y + h > g_dk.rt_h) h = g_dk.rt_h - y;
  if (w < 0) w = 0;
  if (h < 0) h = 0;
  DkScissor sc = { (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h };
  dkCmdBufSetScissors(g_dk.cmdbuf, 0, &sc, 1);
}

static void audit_on_clear_color(DkGlContext *ctx);

void dk_glClear(GLbitfield mask) {
  DK_LOCK();
  DkGlContext *ctx = dkgles_cur_ctx();
  dkgles_flush_rt();
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
  apply_scissor();
  if (mask & GL_COLOR_BUFFER_BIT) {
    if (ctx->cur_draw_fbo == 0) {
      uint32_t cm = (g_dk.color_mask[0][0] ? DkColorMask_R : 0) |
                    (g_dk.color_mask[0][1] ? DkColorMask_G : 0) |
                    (g_dk.color_mask[0][2] ? DkColorMask_B : 0) |
                    (g_dk.color_mask[0][3] ? DkColorMask_A : 0);
      dkCmdBufClearColorFloat(g_dk.cmdbuf, 0, cm,
                              g_dk.clear_color[0], g_dk.clear_color[1],
                              g_dk.clear_color[2], g_dk.clear_color[3]);
    } else if (ctx->cur_draw_fbo < DK_MAX_FBOS && g_dk.fbos[ctx->cur_draw_fbo].used) {
      DkGlesFbo *f = &g_dk.fbos[ctx->cur_draw_fbo];
      int nb = (f->num_draw_bufs > 0) ? f->num_draw_bufs : 1;
      if (nb > DK_MAX_MRT) nb = DK_MAX_MRT;
      uint32_t slot_idx = 0;
      for (int i = 0; i < nb; i++) {
        GLenum db = (f->num_draw_bufs > 0) ? f->draw_bufs[i] : GL_COLOR_ATTACHMENT0;
        if (db < GL_COLOR_ATTACHMENT0 || db >= GL_COLOR_ATTACHMENT0 + DK_MAX_MRT) continue;
        int att = (int)(db - GL_COLOR_ATTACHMENT0);
        if (!f->color_id[att]) continue;
        uint32_t cm_i = (g_dk.color_mask[i][0] ? DkColorMask_R : 0) |
                        (g_dk.color_mask[i][1] ? DkColorMask_G : 0) |
                        (g_dk.color_mask[i][2] ? DkColorMask_B : 0) |
                        (g_dk.color_mask[i][3] ? DkColorMask_A : 0);
        float ca = g_dk.clear_color[3];
        if (fbo_slot_has_no_alpha(ctx, i) && cm_i != 0) {
          cm_i |= DkColorMask_A;
          ca = 1.0f;
        }
        dkCmdBufClearColorFloat(g_dk.cmdbuf, slot_idx++, cm_i,
                                g_dk.clear_color[0], g_dk.clear_color[1],
                                g_dk.clear_color[2], ca);
      }
    }
  }
  if ((mask & GL_DEPTH_BUFFER_BIT) || (mask & GL_STENCIL_BUFFER_BIT)) {
    bool clear_d = ((mask & GL_DEPTH_BUFFER_BIT) != 0 && g_dk.depth_write != 0);
    uint8_t st_mask = (mask & GL_STENCIL_BUFFER_BIT) ? (uint8_t)(g_dk.st_wmask_f & 0xFFu) : 0x00u;
    if (clear_d || st_mask != 0) {
      dkCmdBufClearDepthStencil(g_dk.cmdbuf, clear_d, g_dk.clear_depth,
                                st_mask, (uint8_t)(g_dk.clear_stencil & 0xFF));
    }
  }
  g_dk.state_dirty |= DK_DIRTY_SCISSOR | DK_DIRTY_CWRITE;
  if (mask & GL_COLOR_BUFFER_BIT) {
    audit_on_clear_color(ctx);
  }
  DK_UNLOCK();
}

void dk_glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat *value) {
  if (!value) return;
  DK_LOCK();
  DkGlContext *ctx = dkgles_cur_ctx();
  dkgles_flush_rt();
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
  apply_scissor();
  if (buffer == GL_COLOR && drawbuffer >= 0 && drawbuffer < DK_MAX_MRT) {
    uint32_t cm = (g_dk.color_mask[drawbuffer][0] ? DkColorMask_R : 0) |
                  (g_dk.color_mask[drawbuffer][1] ? DkColorMask_G : 0) |
                  (g_dk.color_mask[drawbuffer][2] ? DkColorMask_B : 0) |
                  (g_dk.color_mask[drawbuffer][3] ? DkColorMask_A : 0);
    float ca = value[3];
    if (fbo_slot_has_no_alpha(ctx, drawbuffer) && cm != 0) {
      cm |= DkColorMask_A;
      ca = 1.0f;
    }
    dkCmdBufClearColorFloat(g_dk.cmdbuf, (uint32_t)drawbuffer, cm, value[0], value[1], value[2], ca);
  } else if (buffer == GL_DEPTH) {
    dkCmdBufClearDepthStencil(g_dk.cmdbuf, true, value[0], 0, 0);
  }
  g_dk.state_dirty |= DK_DIRTY_SCISSOR | DK_DIRTY_CWRITE;
  DK_UNLOCK();
}

void dk_glClearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint *value) {
  if (!value) return;
  DK_LOCK();
  dkgles_flush_rt();
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
  apply_scissor();
  if (buffer == GL_COLOR && drawbuffer >= 0 && drawbuffer < DK_MAX_MRT) {
    uint32_t cm = (g_dk.color_mask[drawbuffer][0] ? DkColorMask_R : 0) |
                  (g_dk.color_mask[drawbuffer][1] ? DkColorMask_G : 0) |
                  (g_dk.color_mask[drawbuffer][2] ? DkColorMask_B : 0) |
                  (g_dk.color_mask[drawbuffer][3] ? DkColorMask_A : 0);
    dkCmdBufClearColorUint(g_dk.cmdbuf, (uint32_t)drawbuffer, cm, value[0], value[1], value[2], value[3]);
  }
  g_dk.state_dirty |= DK_DIRTY_SCISSOR;
  DK_UNLOCK();
}

void dk_glClearBufferiv(GLenum buffer, GLint drawbuffer, const GLint *value) {
  if (!value) return;
  DK_LOCK();
  dkgles_flush_rt();
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
  apply_scissor();
  if (buffer == GL_COLOR && drawbuffer >= 0 && drawbuffer < DK_MAX_MRT) {
    uint32_t cm = (g_dk.color_mask[drawbuffer][0] ? DkColorMask_R : 0) |
                  (g_dk.color_mask[drawbuffer][1] ? DkColorMask_G : 0) |
                  (g_dk.color_mask[drawbuffer][2] ? DkColorMask_B : 0) |
                  (g_dk.color_mask[drawbuffer][3] ? DkColorMask_A : 0);
    dkCmdBufClearColorSint(g_dk.cmdbuf, (uint32_t)drawbuffer, cm, value[0], value[1], value[2], value[3]);
  } else if (buffer == GL_STENCIL) {
    uint8_t st_mask = (uint8_t)(g_dk.st_wmask_f & 0xFFu);
    if (st_mask != 0) {
      dkCmdBufClearDepthStencil(g_dk.cmdbuf, false, 0.0f, st_mask, (uint8_t)(value[0] & 0xFF));
    }
  }
  g_dk.state_dirty |= DK_DIRTY_SCISSOR;
  DK_UNLOCK();
}

void dk_glClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil) {
  (void)buffer; (void)drawbuffer;
  DK_LOCK();
  dkgles_flush_rt();
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
  apply_scissor();
  bool clear_d = (g_dk.depth_write != 0);
  uint8_t st_mask = (uint8_t)(g_dk.st_wmask_f & 0xFFu);
  if (clear_d || st_mask != 0) {
    dkCmdBufClearDepthStencil(g_dk.cmdbuf, clear_d, depth, st_mask, (uint8_t)(stencil & 0xFF));
  }
  g_dk.state_dirty |= DK_DIRTY_SCISSOR;
  DK_UNLOCK();
}

extern volatile int g_bh3_in_combat_hud;
extern volatile int g_bh3_ls_active;

static int filter_combat_joystick_quads(DkGlContext *ctx, DkGlesProgram *dp,
                                        DkGlesVao *vao, GLenum mode, GLsizei count,
                                        GLsizei instances, GLint basevertex, uint32_t esz,
                                        const uint8_t *cpu_idx, uint8_t *out_idx) {
  if (DK_UNLIKELY(!g_bh3_in_combat_hud)) return 0;
  if (DK_UNLIKELY((ctx->cur_draw_fbo != 0 && !(g_dk.rt_w == 1280 && g_dk.rt_h == 720)) ||
                  !g_dk.blend_enable[0] || (g_dk.depth_test && g_dk.depth_write))) return 0;
  if (DK_UNLIKELY(mode != GL_TRIANGLES || count < 3 || (count % 3) != 0 || count > 16384 || instances != 1)) return 0;
  if (!dp || dp->ui_o2w_off < 0 || dp->ui_vp_off < 0 || dp->ui_pos_loc < 0 || !dp->vs_ubo || !dp->vs) return 0;
  if ((uint32_t)dp->ui_o2w_off + 64u > dp->vs->ubo_size ||
      (uint32_t)dp->ui_vp_off + 64u > dp->vs->ubo_size) return 0;
  if (!cpu_idx || !out_idx) return 0;

  /* Never cull Unity UI.Text font atlas draws (R8_Unorm alpha-masked glyphs). */
  DkImageFormat tex0_dk = DkImageFormat_None;
  if (dp->fs && dp->fs->num_samplers > 0) {
    uint32_t b0 = dp->fs->samplers[0].binding;
    int u0 = (b0 < DK_MAX_SAMPLERS_PER_SH) ? dp->sampler_units[b0] : 0;
    if (u0 < 0 || u0 >= DK_MAX_TEX_UNITS) u0 = 0;
    GLuint tid0 = ctx->bound_tex_2d[u0];
    if (tid0 > 0 && tid0 < DK_MAX_TEXTURES && g_dk.textures[tid0].used) {
      tex0_dk = g_dk.textures[tid0].dk_fmt;
      if (tex0_dk == DkImageFormat_R8_Unorm) return 0;
    }
  }

  int loc = (int)dp->ui_pos_loc;
  if (loc < 0 || loc >= DK_MAX_ATTRIBS) return 0;
  if (!(vao->enabled_mask & (1u << loc))) return 0;
  const DkVtxAttrib *a = &vao->attribs[loc];
  if (a->type != GL_FLOAT || a->size < 2) return 0;

  GLuint vbo = a->vbo;
  uint32_t stride = a->stride ? (uint32_t)a->stride : (uint32_t)(a->size * 4);
  uint32_t voff0 = (a->vbo > 0) ? (uint32_t)(uintptr_t)a->pointer : 0u;
  if (a->use_binding && a->binding_idx < DK_MAX_ATTRIBS) {
    const DkVtxBinding *b = &vao->bindings[a->binding_idx];
    vbo = b->vbo;
    stride = b->stride ? (uint32_t)b->stride : (uint32_t)(a->size * 4);
    voff0 = (uint32_t)b->offset + a->rel_offset;
  }

  const uint8_t *vbase = NULL;
  uint32_t vbytes = 0;
  if (vbo > 0 && vbo < DK_MAX_BUFFERS && g_dk.buffers[vbo].used) {
    const DkGlesBuffer *vb = &g_dk.buffers[vbo];
    if (vb->cpu_shadow) {
      vbase = vb->cpu_shadow;
      vbytes = vb->size;
    } else if (vb->gpu_synced && vb->gpu_copy_frame == 0 &&
               vb->gpu_off != UINT32_MAX && vb->gpu_pool < DK_MAX_DATA_POOLS &&
               g_dk.data_pools[vb->gpu_pool].cpu_base) {
      vbase = (const uint8_t *)g_dk.data_pools[vb->gpu_pool].cpu_base + vb->gpu_off;
      vbytes = vb->size;
    } else {
      return 0;
    }
  } else if (!a->use_binding && vbo == 0 && a->pointer && (uintptr_t)a->pointer >= 0x10000u) {
    vbase = (const uint8_t *)a->pointer;
    vbytes = 0x7FFFFFFFu;
  } else {
    return 0;
  }
  if (stride < (uint32_t)(a->size * 4)) return 0;

  const float *M  = (const float *)(dp->vs_ubo + (uint32_t)dp->ui_o2w_off);
  const float *VP = (const float *)(dp->vs_ubo + (uint32_t)dp->ui_vp_off);
  /* Restrict strictly to 2D orthographic UI projections so 3D world/particle quads are never culled */
  if (fabsf(VP[3]) > 0.01f || fabsf(VP[7]) > 0.01f ||
      fabsf(VP[11]) > 0.01f || fabsf(VP[15] - 1.0f) > 0.05f) return 0;
  int step = ((count % 6) == 0) ? 6 : 3;
  int nprims = count / step;
  int hidden = 0;

  for (int p = 0; p < nprims; p++) {
    int valid_p = 1;
    float min_px = 1e9f, max_px = -1e9f, min_py = 1e9f, max_py = -1e9f;
    for (int k = 0; k < step; k++) {
      int ii = p * step + k;
      uint32_t vi = (esz == 1) ? cpu_idx[ii]
                  : (esz == 2) ? ((const uint16_t *)cpu_idx)[ii]
                               : ((const uint32_t *)cpu_idx)[ii];
      int64_t ridx = (int64_t)vi + (int64_t)basevertex;
      if (ridx < 0) { valid_p = 0; break; }
      size_t off = (size_t)voff0 + (size_t)ridx * stride;
      if (off + (size_t)(a->size * 4) > vbytes) { valid_p = 0; break; }
      const float *vp = (const float *)(vbase + off);
      float x = vp[0], y = vp[1], z = (a->size >= 3) ? vp[2] : 0.0f;
      float wx = x * M[0] + y * M[4] + z * M[8]  + M[12];
      float wy = x * M[1] + y * M[5] + z * M[9]  + M[13];
      float wz = x * M[2] + y * M[6] + z * M[10] + M[14];
      float ww = x * M[3] + y * M[7] + z * M[11] + M[15];
      float cx = wx * VP[0] + wy * VP[4] + wz * VP[8]  + ww * VP[12];
      float cy = wx * VP[1] + wy * VP[5] + wz * VP[9]  + ww * VP[13];
      float cw = wx * VP[3] + wy * VP[7] + wz * VP[11] + ww * VP[15];
      if (cw <= 0.0001f) { valid_p = 0; break; }
      float px = (cx / cw * 0.5f + 0.5f) * 1280.0f;
      float py = (cy / cw * 0.5f + 0.5f) * 720.0f;
      if (px < min_px) min_px = px;
      if (px > max_px) max_px = px;
      if (py < min_py) min_py = py;
      if (py > max_py) max_py = py;
    }
    if (!valid_p) continue;
    float qw = max_px - min_px;
    float qh = max_py - min_py;
    float cx_px = 0.5f * (min_px + max_px);
    float cy_px = 0.5f * (min_py + max_py);
    /* Belt-and-suspenders: keep tiny non-R8 glyph/bitmap-font quads, wide buttons (Leave/Skip), and HP bar. */
    int is_square_like = (step != 6) || (qw <= qh * 1.85f && qh <= qw * 1.85f);
    int hide_p = (is_square_like &&
                  qw <= 420.0f && qh <= 420.0f &&
                  !(step == 6 && qw < 46.0f && qh < 46.0f) &&
                  cx_px >= -40.0f && cx_px <= 305.0f &&
                  cy_px >= -40.0f && cy_px <= 350.0f &&
                  min_px >= -120.0f && max_px <= 440.0f &&
                  min_py >= -120.0f && max_py <= 460.0f &&
                  !(qh < 40.0f && max_px > 300.0f));
    if (hide_p) {
      if (!hidden) memcpy(out_idx, cpu_idx, (size_t)count * esz);
      memset(out_idx + (size_t)p * (size_t)step * esz, 0, (size_t)step * esz);
      hidden++;
    } else if (g_bh3_ls_active && (qw >= 30.0f || qh >= 30.0f) &&
               qw <= 450.0f && qh <= 450.0f && cx_px <= 480.0f && cy_px <= 480.0f &&
               !(cy_px < 70.0f && cx_px > 300.0f)) {
      static int s_miss_log = 0;
      if (s_miss_log < 8) {
        s_miss_log++;
        debugPrintf("[hud/joy-miss] cx=%.0f cy=%.0f [%.0f..%.0f x %.0f..%.0f] sz=%.0fx%.0f cnt=%d step=%d dk=%d fbo=%u\n",
                    cx_px, cy_px, min_px, max_px, min_py, max_py, qw, qh,
                    count, step, (int)tex0_dk, ctx->cur_draw_fbo);
      }
    }
  }
  if (hidden > 0) {
    static int s_joy_log = 0;
    if (s_joy_log < 8) {
      s_joy_log++;
      debugPrintf("[hud/joy] hid %d/%d prims (step=%d fbo=%u depth=%d/%d rt=%dx%d)\n",
                  hidden, nprims, step, ctx->cur_draw_fbo, g_dk.depth_test, g_dk.depth_write,
                  g_dk.rt_w, g_dk.rt_h);
    }
  }
  return hidden;
}

/* ---- Maxwell 3x16 / 3x8 vertex attribute unpacking cache --------------- */
static float rp_f16_to_f32(uint16_t h);
static float rp_uf11_to_f32(uint32_t v);
static float rp_uf10_to_f32(uint32_t v);
static uint8_t rp_f32_to_u8(float f);

#define DK_VTX3X_CACHE_SZ 64
typedef struct {
  GLuint    vbo;
  uint32_t  update_count;
  uint32_t  voff;
  uint32_t  stride;
  GLenum    type;
  GLboolean normalized;
  uint8_t   is_int;
  uint32_t  nverts;
  uint8_t   gpu_pool;
  uint32_t  gpu_off;
  uint32_t  gpu_cap;
  uint64_t  stamp;
} DkVtx3xCacheEntry;

static DkVtx3xCacheEntry g_vtx3x_cache[DK_VTX3X_CACHE_SZ];
static uint64_t g_vtx3x_stamp = 1;

void dkgles_vtx3x_invalidate_buf(GLuint vbo) {
  if (vbo == 0) return;
  for (int i = 0; i < DK_VTX3X_CACHE_SZ; i++) {
    if (g_vtx3x_cache[i].vbo == vbo) {
      if (g_vtx3x_cache[i].gpu_cap > 0 && g_vtx3x_cache[i].gpu_off != UINT32_MAX) {
        dkgles_defer_data_free(g_vtx3x_cache[i].gpu_pool, g_vtx3x_cache[i].gpu_off);
      }
      memset(&g_vtx3x_cache[i], 0, sizeof(g_vtx3x_cache[i]));
      g_vtx3x_cache[i].gpu_off = UINT32_MAX;
    }
  }
}

static void unpack_vtx3x_to_f32(const uint8_t *src, uint32_t stride, uint32_t nverts,
                                GLenum type, GLboolean normalized, float *dst) {
  for (uint32_t i = 0; i < nverts; i++) {
    const uint8_t *p = src + (size_t)i * stride;
    float *o = dst + (size_t)i * 3u;
    switch (type) {
      case GL_HALF_FLOAT:
      case 0x8D61 /* GL_HALF_FLOAT_OES */: {
        uint16_t h[3];
        memcpy(h, p, 6);
        o[0] = rp_f16_to_f32(h[0]);
        o[1] = rp_f16_to_f32(h[1]);
        o[2] = rp_f16_to_f32(h[2]);
        break;
      }
      case GL_SHORT: {
        int16_t s[3];
        memcpy(s, p, 6);
        for (int k = 0; k < 3; k++) {
          float v = normalized ? ((float)s[k] / 32767.0f) : (float)s[k];
          if (normalized && v < -1.0f) v = -1.0f;
          o[k] = v;
        }
        break;
      }
      case GL_UNSIGNED_SHORT: {
        uint16_t u[3];
        memcpy(u, p, 6);
        for (int k = 0; k < 3; k++) {
          o[k] = normalized ? ((float)u[k] / 65535.0f) : (float)u[k];
        }
        break;
      }
      case GL_BYTE: {
        int8_t b[3];
        memcpy(b, p, 3);
        for (int k = 0; k < 3; k++) {
          float v = normalized ? ((float)b[k] / 127.0f) : (float)b[k];
          if (normalized && v < -1.0f) v = -1.0f;
          o[k] = v;
        }
        break;
      }
      case GL_UNSIGNED_BYTE:
      default: {
        uint8_t u[3];
        memcpy(u, p, 3);
        for (int k = 0; k < 3; k++) {
          o[k] = normalized ? ((float)u[k] / 255.0f) : (float)u[k];
        }
        break;
      }
    }
  }
}

static DkGpuAddr get_or_build_vtx3x_static(GLuint vbo, DkGlesBuffer *vb, uint32_t voff,
                                           uint32_t stride, GLenum type, GLboolean normalized,
                                           int is_int, uint32_t nverts, const uint8_t *src) {
  uint32_t need = nverts * 12u;
  uint32_t cap = (need + 255u) & ~255u;
  int empty = -1, lru = 0;
  uint64_t best_stamp = UINT64_MAX;
  for (int i = 0; i < DK_VTX3X_CACHE_SZ; i++) {
    DkVtx3xCacheEntry *c = &g_vtx3x_cache[i];
    if (c->vbo == vbo && c->update_count == vb->update_count &&
        c->voff == voff && c->stride == stride && c->type == type &&
        c->normalized == normalized && c->is_int == (uint8_t)is_int &&
        c->nverts == nverts && c->gpu_cap >= need &&
        c->gpu_off != UINT32_MAX && c->gpu_pool < DK_MAX_DATA_POOLS &&
        g_dk.data_pools[c->gpu_pool].mem) {
      c->stamp = g_vtx3x_stamp++;
      return g_dk.data_pools[c->gpu_pool].gpu_base + c->gpu_off;
    }
    if (c->vbo == 0 && empty < 0) empty = i;
    if (c->stamp < best_stamp) { best_stamp = c->stamp; lru = i; }
  }
  int slot = (empty >= 0) ? empty : lru;
  DkVtx3xCacheEntry *c = &g_vtx3x_cache[slot];
  if (c->vbo != 0 && c->gpu_cap > 0 && c->gpu_off != UINT32_MAX) {
    dkgles_defer_data_free(c->gpu_pool, c->gpu_off);
  }
  memset(c, 0, sizeof(*c));
  c->gpu_off = UINT32_MAX;
  uint8_t pool = 0;
  uint32_t off = dkgles_data_alloc(cap, 256, &pool);
  if (off == UINT32_MAX || pool >= DK_MAX_DATA_POOLS || !g_dk.data_pools[pool].cpu_base) {
    return 0;
  }
  float *dst = (float *)((uint8_t *)g_dk.data_pools[pool].cpu_base + off);
  unpack_vtx3x_to_f32(src, stride, nverts, type, normalized, dst);
  g_dk.xfer_dirty |= DK_XFER_BUF;
  c->vbo = vbo;
  c->update_count = vb->update_count;
  c->voff = voff;
  c->stride = stride;
  c->type = type;
  c->normalized = normalized;
  c->is_int = (uint8_t)is_int;
  c->nverts = nverts;
  c->gpu_pool = pool;
  c->gpu_off = off;
  c->gpu_cap = cap;
  c->stamp = g_vtx3x_stamp++;
  return g_dk.data_pools[pool].gpu_base + off;
}

/* ---- Draw state emission ----------------------------------------------- */
static int prepare_draw(uint32_t client_vtx_hint) {
  DkGlContext *ctx = dkgles_cur_ctx();
  if (ctx->cur_program == 0 || ctx->cur_program >= DK_MAX_PROGRAMS) return 0;
  DkGlesProgram *p = &g_dk.programs[ctx->cur_program];
  if (!p->used || !p->linked || !p->vs || !p->fs ||
      (g_dk.fallback_vs && p->vs == g_dk.fallback_vs)) {
    static int n_pd;
    if (n_pd < 3) { n_pd++; debugPrintf("[dkgles3] skip draw prog=%u used=%d linked=%d vs=%p fs=%p\n", ctx->cur_program, p->used, p->linked, (void*)p->vs, (void*)p->fs); }
    return 0;
  }

  dkgles_ensure_frame();
  uint64_t prep_t0 = armGetSystemTick();

  /* Stage all dynamic VBO/client/default-attrib data FIRST, then UBOs, BEFORE
   * binding RT or pipeline state so a mid-frame staging flush can never
   * invalidate already-staged UBO GPU addresses or emitted draw state! */
  DkGlesVao *vao = (ctx->cur_vao > 0 && ctx->cur_vao < DK_MAX_VAOS && g_dk.vaos[ctx->cur_vao].used)
                     ? &g_dk.vaos[ctx->cur_vao] : &ctx->default_vao;
  DkVtxAttribState attribs[DK_MAX_ATTRIBS];
  DkVtxBufferState bufs[DK_MAX_ATTRIBS];
  DkBufExtents exts[DK_MAX_ATTRIBS];
  uint32_t used_mask = 0;
  int max_loc = -1;
  DkGpuAddr vs_ubo_gpu = 0;
  uint32_t vs_ubo_sz = 0;
  DkGpuAddr fs_ubo_gpu = 0;
  uint32_t fs_ubo_sz = 0;
  DkGpuAddr blk_gpu[DK_MAX_UBO_BINDINGS];
  uint32_t  blk_sz[DK_MAX_UBO_BINDINGS];
  uint8_t   buf_tex_ok[2][DK_MAX_SAMPLERS_PER_SH];

  for (int stage_try = 0; stage_try < 2; stage_try++) {
  uint32_t stage_gen = g_dk.flush_gen;
  used_mask = 0;
  max_loc = -1;
  vs_ubo_gpu = 0;
  vs_ubo_sz = 0;
  fs_ubo_gpu = 0;
  fs_ubo_sz = 0;
  memset(blk_gpu, 0, sizeof(blk_gpu));
  memset(blk_sz, 0, sizeof(blk_sz));

  for (uint32_t i = 0; i < p->vs->num_attribs && i < DK_MAX_ATTRIBS; i++) {
    const DkPackAttr *pa = &p->vs->attribs[i];
    if (pa->loc >= DK_MAX_ATTRIBS) continue;
    int uloc = (int)p->attr_user_loc[i];
    if (uloc < 0 || uloc >= DK_MAX_ATTRIBS) continue;
    uint32_t slot = pa->loc;
    if ((int)slot > max_loc) max_loc = (int)slot;
    used_mask |= (1u << slot);
    const DkVtxAttrib *va = &vao->attribs[uloc];
    DkVtxAttribState *as = &attribs[slot];
    memset(as, 0, sizeof(*as));
    memset(&exts[slot], 0, sizeof(exts[slot]));
    if (va->enabled && va->size > 0 && va->type != 0) {
      GLuint vbo = va->vbo;
      GLsizei raw_stride = va->stride;
      GLuint divisor = va->divisor;
      uint32_t voff = (uint32_t)(uintptr_t)va->pointer;
      const void *client_ptr = va->pointer;
      if (va->use_binding && va->binding_idx < DK_MAX_ATTRIBS) {
        const DkVtxBinding *vb_slot = &vao->bindings[va->binding_idx];
        vbo = vb_slot->vbo;
        raw_stride = vb_slot->stride;
        divisor = vb_slot->divisor;
        voff = (uint32_t)vb_slot->offset + va->rel_offset;
        client_ptr = NULL;
      }
      int stride;
      if (va->use_binding) {
        stride = (raw_stride >= 0) ? raw_stride : 0;
        if (stride == 0) {
          static int s_vtx_s0_log = 0;
          if (s_vtx_s0_log < 8) {
            s_vtx_s0_log++;
            debugPrintf("[dkgles3/VTX-STRIDE0] prog=%u slot=%u uloc=%d vbo=%u off=%u sz=%d type=0x%x\n",
                        ctx->cur_program, slot, uloc, vbo, voff, va->size, va->type);
          }
        }
      } else if (raw_stride > 0) {
        stride = raw_stride;
      } else if (va->type == GL_UNSIGNED_INT_2_10_10_10_REV || va->type == GL_INT_2_10_10_10_REV) {
        stride = 4;
      } else {
        stride = va->size * gl_type_bytes(va->type);
        if (stride <= 0) stride = 16;
      }
      as->bufferId = slot;
      as->offset = 0;
      as->size = map_vtx_size(va->size, va->type);
      as->type = map_vtx_type(va->type, va->normalized, va->is_int);
      bufs[slot].stride = (uint32_t)stride;
      bufs[slot].divisor = divisor;
      {
        /* One-shot unique vertex format diagnostic (32 menu + 64 combat-only) */
        typedef struct {
          GLint sz; GLenum type; GLboolean norm; uint8_t is_int;
          int stride; uint32_t mod4; uint8_t bind; uint32_t name_h;
        } VtxFmtKey;
        uint32_t m4 = voff & 3u;
        uint32_t nh = 2166136261u;
        for (const char *np = pa->name; *np; np++) {
          nh ^= (uint8_t)*np;
          nh *= 16777619u;
        }
        if (m4 != 0 || (stride & 3) != 0) {
          static int s_va_n = 0;
          if (s_va_n < 16) {
            s_va_n++;
            debugPrintf("[dkgles3/VTX-ALIGN] attr=%s sz=%d type=0x%x norm=%d stride=%d voff_mod4=%u bind=%d prog=%u slot=%u vs=%016llx\n",
                        pa->name, va->size, va->type, (int)va->normalized, stride, m4,
                        va->use_binding, ctx->cur_program, slot, (unsigned long long)p->vs->hash);
          }
        }
        if (g_bh3_in_combat_hud) {
          static VtxFmtKey s_vfc_seen[64];
          static int s_vfc_n = 0;
          int seen = 0;
          for (int vi = 0; vi < s_vfc_n; vi++) {
            if (s_vfc_seen[vi].sz == va->size && s_vfc_seen[vi].type == va->type &&
                s_vfc_seen[vi].norm == va->normalized && s_vfc_seen[vi].is_int == (uint8_t)va->is_int &&
                s_vfc_seen[vi].stride == stride && s_vfc_seen[vi].mod4 == m4 &&
                s_vfc_seen[vi].bind == (uint8_t)va->use_binding && s_vfc_seen[vi].name_h == nh) {
              seen = 1; break;
            }
          }
          if (!seen && s_vfc_n < 64) {
            s_vfc_seen[s_vfc_n++] = (VtxFmtKey){ va->size, va->type, va->normalized,
                                                 (uint8_t)va->is_int, stride, m4,
                                                 (uint8_t)va->use_binding, nh };
            debugPrintf("[dkgles3/VTX-COMBAT] attr=%s sz=%d type=0x%x norm=%d int=%d stride=%d voff_mod4=%u bind=%d prog=%u slot=%u vs=%016llx\n",
                        pa->name, va->size, va->type, (int)va->normalized, va->is_int, stride, m4,
                        va->use_binding, ctx->cur_program, slot, (unsigned long long)p->vs->hash);
          }
        } else {
          static VtxFmtKey s_vf_seen[32];
          static int s_vf_n = 0;
          int seen = 0;
          for (int vi = 0; vi < s_vf_n; vi++) {
            if (s_vf_seen[vi].sz == va->size && s_vf_seen[vi].type == va->type &&
                s_vf_seen[vi].norm == va->normalized && s_vf_seen[vi].is_int == (uint8_t)va->is_int &&
                s_vf_seen[vi].stride == stride && s_vf_seen[vi].mod4 == m4 &&
                s_vf_seen[vi].bind == (uint8_t)va->use_binding) {
              seen = 1; break;
            }
          }
          if (!seen && s_vf_n < 32) {
            s_vf_seen[s_vf_n++] = (VtxFmtKey){ va->size, va->type, va->normalized,
                                               (uint8_t)va->is_int, stride, m4,
                                               (uint8_t)va->use_binding, 0 };
            debugPrintf("[dkgles3/VTX-FMT] sz=%d type=0x%x norm=%d int=%d stride=%d voff_mod4=%u bind=%d prog=%u slot=%u\n",
                        va->size, va->type, (int)va->normalized, va->is_int, stride, m4,
                        va->use_binding, ctx->cur_program, slot);
          }
        }
      }
      int emu_3x = (va->size == 3 && !va->is_int &&
                    (gl_type_bytes(va->type) == 2 || gl_type_bytes(va->type) == 1));
      if (emu_3x) {
        static int s_vtx3x_log = 0;
        uint32_t elem_bytes = 3u * (uint32_t)gl_type_bytes(va->type);
        DkGpuAddr out_gpu = 0;
        uint32_t out_bytes = 0;
        if (vbo > 0 && vbo < DK_MAX_BUFFERS && g_dk.buffers[vbo].used) {
          DkGlesBuffer *vb = &g_dk.buffers[vbo];
          if (s_vtx3x_log < 16) {
            s_vtx3x_log++;
            debugPrintf("[dkgles3/VTX-3X] prog=%u slot=%u vbo=%u sz=%d type=0x%x norm=%d stride=%d voff=%u vb_sz=%u\n",
                        ctx->cur_program, slot, vbo, va->size, va->type, (int)va->normalized,
                        stride, voff, vb->size);
          }
          if (voff < vb->size && (vb->size - voff) >= elem_bytes) {
            uint32_t nverts = (stride > 0) ? ((vb->size - voff - elem_bytes) / (uint32_t)stride + 1u) : 1u;
            const uint8_t *src = NULL;
            if (vb->cpu_shadow) {
              src = vb->cpu_shadow + voff;
            } else if (vb->gpu_synced && vb->gpu_copy_frame == 0 && vb->gpu_off != UINT32_MAX &&
                       vb->gpu_pool < DK_MAX_DATA_POOLS && g_dk.data_pools[vb->gpu_pool].cpu_base) {
              src = (const uint8_t *)g_dk.data_pools[vb->gpu_pool].cpu_base + vb->gpu_off + voff;
            } else {
              dkgles_buf_ensure_cpu_shadow(vb);
              if (vb->cpu_shadow) src = vb->cpu_shadow + voff;
            }
            if (src && nverts > 0) {
              out_bytes = nverts * 12u;
              if (vb->update_count <= 1 && nverts <= 262144u) {
                out_gpu = get_or_build_vtx3x_static(vbo, vb, voff, (uint32_t)stride,
                                                    va->type, va->normalized, va->is_int,
                                                    nverts, src);
              }
              if (!out_gpu && out_bytes <= DK_STAGING_SIZE - 65536u) {
                DkStageAlloc st = dkgles_staging_alloc(out_bytes, 16);
                if (st.cpu) {
                  unpack_vtx3x_to_f32(src, (uint32_t)stride, nverts, va->type, va->normalized, (float *)st.cpu);
                  out_gpu = st.gpu;
                }
              }
            }
          }
        } else if (client_ptr) {
          uint32_t nverts = client_vtx_hint ? client_vtx_hint : 4u;
          out_bytes = nverts * 12u;
          DkStageAlloc st = dkgles_staging_alloc(out_bytes, 16);
          if (st.cpu) {
            unpack_vtx3x_to_f32((const uint8_t *)client_ptr, (uint32_t)stride, nverts,
                                va->type, va->normalized, (float *)st.cpu);
            out_gpu = st.gpu;
          }
        }
        if (out_gpu && out_bytes > 0) {
          as->size = DkVtxAttribSize_3x32;
          as->type = DkVtxAttribType_Float;
          bufs[slot].stride = 12u;
          exts[slot].addr = out_gpu;
          exts[slot].size = out_bytes;
        } else {
          exts[slot].addr = g_dk.staging_gpu[g_dk.frame_slot];
          exts[slot].size = 256;
        }
      } else if (vbo > 0 && vbo < DK_MAX_BUFFERS && g_dk.buffers[vbo].used) {
        DkGlesBuffer *vb = &g_dk.buffers[vbo];
        DkGpuAddr vb_gpu = dkgles_get_buffer_gpu(vb);
        if (vb_gpu && voff < vb->size) {
          exts[slot].addr = vb_gpu + voff;
          exts[slot].size = vb->size - voff;
        } else {
          exts[slot].addr = g_dk.staging_gpu[g_dk.frame_slot];
          exts[slot].size = 256;
        }
      } else if (client_ptr) {
        uint32_t cstride = (stride > 0) ? (uint32_t)stride : 16u;
        uint32_t bytes = cstride * (client_vtx_hint ? client_vtx_hint : 4u);
        DkStageAlloc st = dkgles_staging_alloc(bytes, 16);
        if (st.cpu) {
          memcpy(st.cpu, client_ptr, bytes);
          exts[slot].addr = st.gpu;
          exts[slot].size = bytes;
        } else {
          exts[slot].addr = g_dk.staging_gpu[g_dk.frame_slot];
          exts[slot].size = 256;
        }
      } else {
        exts[slot].addr = g_dk.staging_gpu[g_dk.frame_slot];
        exts[slot].size = 16;
      }
    } else {
      /* Constant default attribute (1 vertex, stride 0; cached per frame/gen) */
      DkGpuAddr da_gpu = g_dk.default_attr_gpu[uloc];
      if (!da_gpu || g_dk.default_attr_frame[uloc] != g_dk.frame_count ||
          g_dk.default_attr_gen[uloc] != g_dk.flush_gen) {
        DkStageAlloc st = dkgles_staging_alloc(16, 16);
        if (st.cpu) {
          memcpy(st.cpu, g_dk.default_attribs[uloc], 16);
          da_gpu = st.gpu;
          g_dk.default_attr_gpu[uloc] = da_gpu;
          g_dk.default_attr_frame[uloc] = g_dk.frame_count;
          g_dk.default_attr_gen[uloc] = g_dk.flush_gen;
        }
      }
      as->bufferId = slot;
      as->offset = 0;
      as->size = DkVtxAttribSize_4x32;
      as->type = DkVtxAttribType_Float;
      bufs[slot].stride = 0;
      bufs[slot].divisor = 0;
      exts[slot].addr = da_gpu ? da_gpu : g_dk.staging_gpu[g_dk.frame_slot];
      exts[slot].size = 16;
    }
  }

  /* Stage VS/FS _DK_UBO (slot 0) AFTER vertex staging so a mid-frame flush can't stale them */
  if (p->vs->ubo_size > 0 && p->vs->ubo_size <= DK_MAX_SHADOW_UBO && p->vs_ubo) {
    uint32_t alloc_sz = (p->vs->ubo_size + 255u) & ~255u;
    if (!p->vs_ubo_dirty && p->vs_ubo_gpu &&
        p->vs_ubo_frame == g_dk.frame_count && p->vs_ubo_gen == g_dk.flush_gen) {
      vs_ubo_gpu = p->vs_ubo_gpu;
      vs_ubo_sz = alloc_sz;
    } else {
      DkStageAlloc st = dkgles_staging_alloc(alloc_sz, DK_UNIFORM_BUF_ALIGNMENT);
      if (st.cpu) {
        memcpy(st.cpu, p->vs_ubo, p->vs->ubo_size);
        if (alloc_sz > p->vs->ubo_size)
          memset((uint8_t *)st.cpu + p->vs->ubo_size, 0, alloc_sz - p->vs->ubo_size);
        vs_ubo_gpu = st.gpu;
        vs_ubo_sz = alloc_sz;
        p->vs_ubo_gpu = st.gpu;
        p->vs_ubo_frame = g_dk.frame_count;
        p->vs_ubo_gen = g_dk.flush_gen;
        p->vs_ubo_dirty = 0;
        g_dk.perf_ubo_up++;
      }
    }
  }
  if (p->fs->ubo_size > 0 && p->fs->ubo_size <= DK_MAX_SHADOW_UBO && p->fs_ubo) {
    uint32_t alloc_sz = (p->fs->ubo_size + 255u) & ~255u;
    if (!p->fs_ubo_dirty && p->fs_ubo_gpu &&
        p->fs_ubo_frame == g_dk.frame_count && p->fs_ubo_gen == g_dk.flush_gen) {
      fs_ubo_gpu = p->fs_ubo_gpu;
      fs_ubo_sz = alloc_sz;
    } else {
      DkStageAlloc st = dkgles_staging_alloc(alloc_sz, DK_UNIFORM_BUF_ALIGNMENT);
      if (st.cpu) {
        memcpy(st.cpu, p->fs_ubo, p->fs->ubo_size);
        if (alloc_sz > p->fs->ubo_size)
          memset((uint8_t *)st.cpu + p->fs->ubo_size, 0, alloc_sz - p->fs->ubo_size);
        fs_ubo_gpu = st.gpu;
        fs_ubo_sz = alloc_sz;
        p->fs_ubo_gpu = st.gpu;
        p->fs_ubo_frame = g_dk.frame_count;
        p->fs_ubo_gen = g_dk.flush_gen;
        p->fs_ubo_dirty = 0;
        g_dk.perf_ubo_up++;
      }
    }
  }

  /* Stage any real GLES3 std140 UBO blocks (slots 1..15) before RT/state bind */
  for (int bi = 0; bi < p->num_prog_ubos; bi++) {
    const DkProgUboBlock *pb = &p->prog_ubos[bi];
    if (pb->gl_binding >= DK_MAX_UBO_BINDINGS) continue;
    const DkUboBinding *ub = &ctx->ubo_bindings[pb->gl_binding];
    if (ub->buf == 0 || ub->buf >= DK_MAX_BUFFERS || !g_dk.buffers[ub->buf].used) continue;
    DkGlesBuffer *b = &g_dk.buffers[ub->buf];
    DkGpuAddr base = dkgles_get_buffer_gpu(b);
    if (!base || ub->offset >= b->size) continue;
    uint32_t avail = b->size - ub->offset;
    uint32_t req = (ub->size > 0 && ub->size < avail) ? ub->size : avail;
    if (pb->size > 0 && req < pb->size && pb->size <= avail) req = pb->size;
    uint32_t asz = (req + 255u) & ~255u;
    if (asz < 256u) asz = 256u;
    if (asz > 65536u) asz = 65536u;
    blk_gpu[bi] = base + ub->offset;
    blk_sz[bi] = asz;
  }
  /* Sync any GL_SAMPLER_BUFFER textures BEFORE RT/state bind so a staging flush cannot wipe state */
  memset(buf_tex_ok, 0, sizeof(buf_tex_ok));
  for (int stg = 0; stg < 2; stg++) {
    const DkPackEntry *pe = (stg == 0) ? p->vs : p->fs;
    int *sunits = (stg == 0) ? p->vs_sampler_units : p->sampler_units;
    for (uint32_t i = 0; i < pe->num_samplers && i < DK_MAX_SAMPLERS_PER_SH; i++) {
      if (pe->samplers[i].gl_type != 0x8DC2u /* GL_SAMPLER_BUFFER */) continue;
      uint32_t b = pe->samplers[i].binding;
      int unit = (b < DK_MAX_SAMPLERS_PER_SH) ? sunits[b] : 0;
      if (unit < 0 || unit >= DK_MAX_TEX_UNITS) unit = 0;
      GLuint tid = ctx->bound_tex_buffer[unit];
      DkGlesTexture *t = (tid > 0 && tid < DK_MAX_TEXTURES) ? &g_dk.textures[tid] : NULL;
      if (t && t->used && t->is_buf_tex && dkgles_sync_buf_tex(t)) {
        buf_tex_ok[stg][i] = 1;
      }
    }
  }
  if (g_dk.flush_gen == stage_gen) break;
  }

  if (g_dk.frame_count < 8) {
    dkgles_record_op("draw prog=%u vs=%016llx fs=%016llx fbo=%u",
                     ctx->cur_program,
                     (unsigned long long)p->vs->hash,
                     (unsigned long long)p->fs->hash,
                     ctx->cur_draw_fbo);
  }

  dkgles_flush_rt();

  if (g_dk.desc_dirty) g_dk.xfer_dirty |= DK_XFER_DESC;
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();

  uint32_t dirty = g_dk.state_dirty;
  if (dirty & DK_DIRTY_VP) {
    DkViewport vp = {
      (float)g_dk.vp_x, (float)g_dk.vp_y,
      (float)(g_dk.vp_w > 0 ? g_dk.vp_w : (g_dk.rt_w > 0 ? g_dk.rt_w : 1)),
      (float)(g_dk.vp_h > 0 ? g_dk.vp_h : (g_dk.rt_h > 0 ? g_dk.rt_h : 1)),
      g_dk.depth_near, g_dk.depth_far
    };
    dkCmdBufSetViewports(g_dk.cmdbuf, 0, &vp, 1);
  }
  if (dirty & DK_DIRTY_SCISSOR) {
    apply_scissor();
  }
  if (dirty & DK_DIRTY_RASTER) {
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    if (!g_dk.cull_enable) rs.cullMode = DkFace_None;
    else if (g_dk.cull_mode == GL_FRONT) rs.cullMode = DkFace_Front;
    else if (g_dk.cull_mode == GL_FRONT_AND_BACK) rs.cullMode = DkFace_FrontAndBack;
    else rs.cullMode = DkFace_Back;
    rs.frontFace = (g_dk.front_face == GL_CW) ? DkFrontFace_CW : DkFrontFace_CCW;
    rs.depthBiasEnableMask = g_dk.poly_offset_fill ? DkPolygonFlag_Fill : 0;
    dkCmdBufBindRasterizerState(g_dk.cmdbuf, &rs);
    if (g_dk.poly_offset_fill) {
      dkCmdBufSetDepthBias(g_dk.cmdbuf, g_dk.poly_offset_units, 0.0f, g_dk.poly_offset_factor);
    }
  }
  if (dirty & DK_DIRTY_MS) {
    DkMultisampleState ms;
    dkMultisampleStateDefaults(&ms);
    dkCmdBufBindMultisampleState(g_dk.cmdbuf, &ms);
  }
  if (dirty & DK_DIRTY_COLOR) {
    DkColorState cs;
    dkColorStateDefaults(&cs);
    for (int i = 0; i < DK_MAX_MRT; i++)
      dkColorStateSetBlendEnable(&cs, i, g_dk.blend_enable[i] != 0);
    dkCmdBufBindColorState(g_dk.cmdbuf, &cs);
  }
  if (dirty & DK_DIRTY_CWRITE) {
    DkColorWriteState cws;
    dkColorWriteStateDefaults(&cws);
    for (int i = 0; i < DK_MAX_MRT; i++) {
      uint32_t cm = (g_dk.color_mask[i][0] ? DkColorMask_R : 0) |
                    (g_dk.color_mask[i][1] ? DkColorMask_G : 0) |
                    (g_dk.color_mask[i][2] ? DkColorMask_B : 0) |
                    (g_dk.color_mask[i][3] ? DkColorMask_A : 0);
      if (fbo_slot_has_no_alpha(ctx, i)) {
        cm &= ~(uint32_t)DkColorMask_A;
      }
      dkColorWriteStateSetMask(&cws, i, cm);
    }
    dkCmdBufBindColorWriteState(g_dk.cmdbuf, &cws);
  }
  if (dirty & DK_DIRTY_BLEND) {
    for (int i = 0; i < DK_MAX_MRT; i++) {
      DkBlendState bs;
      dkBlendStateDefaults(&bs);
      dkBlendStateSetOps(&bs, dkgles_map_blend_op(g_dk.blend_eq_rgb[i]),
                              dkgles_map_blend_op(g_dk.blend_eq_a[i]));
      dkBlendStateSetFactors(&bs, dkgles_map_blend_factor(g_dk.blend_src_rgb[i]),
                                  dkgles_map_blend_factor(g_dk.blend_dst_rgb[i]),
                                  dkgles_map_blend_factor(g_dk.blend_src_a[i]),
                                  dkgles_map_blend_factor(g_dk.blend_dst_a[i]));
      dkCmdBufBindBlendState(g_dk.cmdbuf, (uint32_t)i, &bs);
    }
    dkCmdBufSetBlendConst(g_dk.cmdbuf, g_dk.blend_const[0], g_dk.blend_const[1],
                          g_dk.blend_const[2], g_dk.blend_const[3]);
  }
  if (dirty & DK_DIRTY_DEPTH) {
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = g_dk.depth_test ? 1 : 0;
    ds.depthWriteEnable = g_dk.depth_write ? 1 : 0;
    ds.depthCompareOp = dkgles_map_cmp(g_dk.depth_func);
    ds.stencilTestEnable = g_dk.stencil_test ? 1 : 0;
    ds.stencilFrontFailOp = dkgles_map_stencil_op(g_dk.st_sfail_f);
    ds.stencilFrontDepthFailOp = dkgles_map_stencil_op(g_dk.st_dfail_f);
    ds.stencilFrontPassOp = dkgles_map_stencil_op(g_dk.st_dpass_f);
    ds.stencilFrontCompareOp = dkgles_map_cmp(g_dk.st_func_f);
    ds.stencilBackFailOp = dkgles_map_stencil_op(g_dk.st_sfail_b);
    ds.stencilBackDepthFailOp = dkgles_map_stencil_op(g_dk.st_dfail_b);
    ds.stencilBackPassOp = dkgles_map_stencil_op(g_dk.st_dpass_b);
    ds.stencilBackCompareOp = dkgles_map_cmp(g_dk.st_func_b);
    dkCmdBufBindDepthStencilState(g_dk.cmdbuf, &ds);
    if (g_dk.stencil_test) {
      dkCmdBufSetStencil(g_dk.cmdbuf, DkFace_Front, (uint8_t)g_dk.st_wmask_f,
                         (uint8_t)g_dk.st_ref_f, (uint8_t)g_dk.st_mask_f);
      dkCmdBufSetStencil(g_dk.cmdbuf, DkFace_Back, (uint8_t)g_dk.st_wmask_b,
                         (uint8_t)g_dk.st_ref_b, (uint8_t)g_dk.st_mask_b);
    }
  }
  /* Lazy-upload shaders if not yet resident in GPU code pool */
  dkgles_ensure_shader_uploaded((DkPackEntry *)p->vs);
  dkgles_ensure_shader_uploaded((DkPackEntry *)p->fs);
  if (g_dk.code_dirty) {
    dkgles_barrier(DkBarrier_Primitives,
                   DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);
    g_dk.code_dirty = 0;
  }
  if (!p->vs->uploaded || !p->fs->uploaded) {
    static int n_skip;
    if (n_skip < 12) {
      n_skip++;
      debugPrintf("[dkgles3/ERR] skipping draw: shader not uploaded (vs=%016llx up=%d fail=%d, fs=%016llx up=%d fail=%d)\n",
                  (unsigned long long)p->vs->hash, (int)p->vs->uploaded, (int)p->vs->load_failed,
                  (unsigned long long)p->fs->hash, (int)p->fs->uploaded, (int)p->fs->load_failed);
    }
    return 0;
  }

  if ((dirty & DK_DIRTY_SHADER) || g_dk.bound_program != ctx->cur_program) {
    const DkShader *sh_ptrs[2] = { &p->vs->dk_shader, &p->fs->dk_shader };
    dkCmdBufBindShaders(g_dk.cmdbuf, DkStageFlag_Vertex | DkStageFlag_Fragment, sh_ptrs, 2);
    dkgles_note_gpfifo(1);
    g_dk.bound_program = ctx->cur_program;
    g_dk.perf_sh_sw++;
  }
  g_dk.state_dirty = 0;

  /* Uniform buffers: slot 0 (_DK_UBO) + slots 1..15 (real std140 UBO blocks) */
  if (vs_ubo_gpu && vs_ubo_sz > 0 &&
      (g_dk.bound_vs_ubos[0] != vs_ubo_gpu || g_dk.bound_vs_ubo_sz[0] != vs_ubo_sz)) {
    dkCmdBufBindUniformBuffer(g_dk.cmdbuf, DkStage_Vertex, 0, vs_ubo_gpu, vs_ubo_sz);
    g_dk.bound_vs_ubos[0] = vs_ubo_gpu;
    g_dk.bound_vs_ubo_sz[0] = vs_ubo_sz;
  }
  if (fs_ubo_gpu && fs_ubo_sz > 0 &&
      (g_dk.bound_fs_ubos[0] != fs_ubo_gpu || g_dk.bound_fs_ubo_sz[0] != fs_ubo_sz)) {
    dkCmdBufBindUniformBuffer(g_dk.cmdbuf, DkStage_Fragment, 0, fs_ubo_gpu, fs_ubo_sz);
    g_dk.bound_fs_ubos[0] = fs_ubo_gpu;
    g_dk.bound_fs_ubo_sz[0] = fs_ubo_sz;
  }
  for (int bi = 0; bi < p->num_prog_ubos; bi++) {
    if (!blk_gpu[bi] || !blk_sz[bi]) continue;
    const DkProgUboBlock *pb = &p->prog_ubos[bi];
    if (pb->vs_slot >= 1 && pb->vs_slot < 16 &&
        (g_dk.bound_vs_ubos[pb->vs_slot] != blk_gpu[bi] || g_dk.bound_vs_ubo_sz[pb->vs_slot] != blk_sz[bi])) {
      dkCmdBufBindUniformBuffer(g_dk.cmdbuf, DkStage_Vertex, (uint32_t)pb->vs_slot, blk_gpu[bi], blk_sz[bi]);
      g_dk.bound_vs_ubos[pb->vs_slot] = blk_gpu[bi];
      g_dk.bound_vs_ubo_sz[pb->vs_slot] = blk_sz[bi];
    }
    if (pb->fs_slot >= 1 && pb->fs_slot < 16 &&
        (g_dk.bound_fs_ubos[pb->fs_slot] != blk_gpu[bi] || g_dk.bound_fs_ubo_sz[pb->fs_slot] != blk_sz[bi])) {
      dkCmdBufBindUniformBuffer(g_dk.cmdbuf, DkStage_Fragment, (uint32_t)pb->fs_slot, blk_gpu[bi], blk_sz[bi]);
      g_dk.bound_fs_ubos[pb->fs_slot] = blk_gpu[bi];
      g_dk.bound_fs_ubo_sz[pb->fs_slot] = blk_sz[bi];
    }
  }

  /* Textures & Samplers for VS and FS (bind-cached) */
  if (g_dk.desc_dirty) g_dk.xfer_dirty |= DK_XFER_DESC;
  if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
  for (int stg = 0; stg < 2; stg++) {
    const DkPackEntry *pe = (stg == 0) ? p->vs : p->fs;
    DkStage dk_stg = (stg == 0) ? DkStage_Vertex : DkStage_Fragment;
    int *sunits = (stg == 0) ? p->vs_sampler_units : p->sampler_units;
    uint64_t *cache = (stg == 0) ? g_dk.bound_vs_tex_handle : g_dk.bound_tex_handle;
    for (uint32_t i = 0; i < pe->num_samplers; i++) {
      uint32_t b = pe->samplers[i].binding;
      int unit = (b < DK_MAX_SAMPLERS_PER_SH) ? sunits[b] : 0;
      if (unit < 0 || unit >= DK_MAX_TEX_UNITS) unit = 0;
      GLuint glt = pe->samplers[i].gl_type;
      GLuint tid = (glt == 0x8DC2u /* GL_SAMPLER_BUFFER */) ? ctx->bound_tex_buffer[unit] :
                   (glt == GL_SAMPLER_CUBE) ? ctx->bound_tex_cube[unit] :
                   (glt == GL_SAMPLER_2D_ARRAY) ? ctx->bound_tex_2d_array[unit] :
                   (glt == GL_SAMPLER_3D) ? ctx->bound_tex_3d[unit] :
                   ctx->bound_tex_2d[unit];
      DkGlesTexture *t = (tid > 0 && tid < DK_MAX_TEXTURES) ? &g_dk.textures[tid] : NULL;
      GLuint sid = ctx->bound_sampler[unit];
      DkGlesSamplerObj *so = (sid > 0 && sid < DK_MAX_SAMPLER_OBJS) ? &g_dk.samplers[sid] : NULL;
      DkResHandle h;
      if (glt == 0x8DC2u /* GL_SAMPLER_BUFFER */) {
        if (i < DK_MAX_SAMPLERS_PER_SH && buf_tex_ok[stg][i] && t && t->used && t->is_buf_tex) {
          if (g_dk.desc_dirty) g_dk.xfer_dirty |= DK_XFER_DESC;
          if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
          h = dkMakeTextureHandle(t->desc_idx, 0);
        } else {
          h = dkMakeTextureHandle(0, 0);
        }
      } else if (t && t->used && t->has_storage && !t->is_buf_tex &&
                 (t->is_depth || t->sw_etc2 || t->uploaded_mip_mask != 0)) {
        if (t->astc_skip_flag == 1) {
          t->astc_skip_flag = 2;
          static int s_astc_draw_log = 0;
          if (s_astc_draw_log < 16) {
            s_astc_draw_log++;
            debugPrintf("[dkgles3/ASTC-DRAW] tex=%u drawn after skip! lv=%d/%d mask=0x%x\n",
                        tid, (int)t->dk_view.mipLevelOffset, t->levels, (unsigned)t->uploaded_mip_mask);
          }
        }
        uint8_t want_skip = (so && so->used)
                              ? ((so->srgb_decode == 0x8A4Au) ? 1u : 0u)
                              : ((t->srgb_decode == 0x8A4Au) ? 1u : 0u);
        if (t->desc_skip_srgb != want_skip) {
          t->desc_skip_srgb = want_skip;
          dkgles_flush_texture_desc(t);
        }
        uint32_t samp_slot = dkgles_sampler_slot_for(t, so);
        if (g_dk.desc_dirty) g_dk.xfer_dirty |= DK_XFER_DESC;
        if (g_dk.xfer_dirty) dkgles_flush_xfer_barrier();
        h = dkMakeTextureHandle(t->desc_idx, samp_slot);
      } else {
        if (t && t->used && t->has_storage && !t->is_buf_tex &&
            !t->is_depth && !t->sw_etc2 && t->uploaded_mip_mask == 0) {
          g_dk.perf_fallback_tex_binds++;
          static GLuint s_fb_ids[8];
          static int s_fb_cnt = 0;
          int seen = 0;
          for (int fi = 0; fi < s_fb_cnt; fi++) {
            if (s_fb_ids[fi] == tid) { seen = 1; break; }
          }
          if (!seen && s_fb_cnt < 8) {
            s_fb_ids[s_fb_cnt++] = tid;
            debugPrintf("[dkgles3/WARN] fallback_tex bind tid=%u comp=%d tgt=0x%x %dx%d lv=%d dk=%d\n",
                        tid, t->is_compressed, t->target, t->width, t->height, t->levels, (int)t->dk_fmt);
          }
        }
        h = dkMakeTextureHandle(0, 0);
      }
      if (b < DK_MAX_SAMPLERS_PER_SH) {
        uint64_t key = (uint64_t)h + 1u;
        if (cache[b] != key) {
          dkCmdBufBindTexture(g_dk.cmdbuf, dk_stg, b, h);
          cache[b] = key;
          g_dk.perf_tex_b++;
        }
      } else {
        dkCmdBufBindTexture(g_dk.cmdbuf, dk_stg, b, h);
        g_dk.perf_tex_b++;
      }
    }
  }

  /* Bind vertex attributes & buffers (only fill gaps, cache-skip redundant binds) */
  if (max_loc >= 0) {
    uint32_t nbind = (uint32_t)(max_loc + 1);
    for (uint32_t s = 0; s < nbind; s++) {
      if (!(used_mask & (1u << s))) {
        memset(&attribs[s], 0, sizeof(attribs[s]));
        attribs[s].bufferId = s;
        attribs[s].size = DkVtxAttribSize_4x32;
        attribs[s].type = DkVtxAttribType_Float;
        bufs[s].stride = 0;
        bufs[s].divisor = 0;
        memset(&exts[s], 0, sizeof(exts[s]));
        exts[s].addr = g_dk.staging_gpu[g_dk.frame_slot];
        exts[s].size = 16;
      }
    }
    int same = (g_dk.last_vtx_nbind == (int)nbind &&
                memcmp(g_dk.last_vtx_attribs, attribs, nbind * sizeof(attribs[0])) == 0 &&
                memcmp(g_dk.last_vtx_bufs, bufs, nbind * sizeof(bufs[0])) == 0 &&
                memcmp(g_dk.last_vtx_exts, exts, nbind * sizeof(exts[0])) == 0);
    if (!same) {
      dkCmdBufBindVtxAttribState(g_dk.cmdbuf, attribs, nbind);
      dkCmdBufBindVtxBufferState(g_dk.cmdbuf, bufs, nbind);
      dkCmdBufBindVtxBuffers(g_dk.cmdbuf, 0, exts, nbind);
      g_dk.last_vtx_nbind = (int)nbind;
      memcpy(g_dk.last_vtx_attribs, attribs, nbind * sizeof(attribs[0]));
      memcpy(g_dk.last_vtx_bufs, bufs, nbind * sizeof(bufs[0]));
      memcpy(g_dk.last_vtx_exts, exts, nbind * sizeof(exts[0]));
    }
  }
  g_dk.perf_prep_ticks += armGetSystemTick() - prep_t0;
  return 1;
}

static DkIdxFormat map_idx_fmt(GLenum type, uint32_t *elem_sz) {
  if (type == GL_UNSIGNED_BYTE)  { *elem_sz = 1; return DkIdxFormat_Uint8; }
  if (type == GL_UNSIGNED_INT)   { *elem_sz = 4; return DkIdxFormat_Uint32; }
  *elem_sz = 2; return DkIdxFormat_Uint16;
}

static int diag_is_mipmapped(GLenum minf) {
  return (minf == GL_NEAREST_MIPMAP_NEAREST ||
          minf == GL_LINEAR_MIPMAP_NEAREST ||
          minf == GL_NEAREST_MIPMAP_LINEAR ||
          minf == GL_LINEAR_MIPMAP_LINEAR);
}

static int diag_is_npot(int w, int h) {
  return (w > 0 && (w & (w - 1)) != 0) || (h > 0 && (h & (h - 1)) != 0);
}

static uint16_t diag_full_mip_mask(int levels) {
  if (levels <= 0) return 0;
  int ml = (levels > 16) ? 16 : levels;
  return (uint16_t)((ml == 16) ? 0xFFFFu : ((1u << ml) - 1u));
}

void dkgles_diag_begin_frame(void) {
  /* Test #13 already captured all 4 combat snapshots; disable unbuffered render_diag.log
   * to remove 360-533 ms spikes during Build #14 (1-shot tex_probe replaces it). */
  return;
  int in_c = g_bh3_in_combat_hud ? 1 : 0;
  if (in_c && !g_dk.diag_prev_in_combat) {
    g_dk.diag_combat_enter_frame = g_dk.frame_count;
  }
  g_dk.diag_prev_in_combat = in_c;

  if (!in_c || g_dk.diag_snapshots_taken >= 4 || g_dk.diag_capture_active) return;

  int trigger = 0;
  if (g_dk.diag_snapshots_taken == 0) {
    if (g_dk.frame_count >= g_dk.diag_combat_enter_frame + 120u) trigger = 1;
  } else if (g_dk.diag_snapshots_taken == 1) {
    if (g_dk.frame_count >= g_dk.diag_last_snap_frame + 600u) trigger = 1;
  } else {
    if (g_dk.tex_alloc_raw >= g_dk.diag_last_snap_raw + 100u &&
        g_dk.frame_count >= g_dk.diag_last_snap_frame + 120u) {
      trigger = 1;
    }
  }
  if (!trigger) return;

  char path[640];
  snprintf(path, sizeof(path), "%s/logs/render_diag.log", cp_game_root());
  FILE *fp = fopen_fake(path, (g_dk.diag_snapshots_taken == 0) ? "wb" : "ab");
  if (!fp) return;

  g_dk.diag_fp = fp;
  g_dk.diag_capture_active = 1;
  g_dk.diag_frame_draws = 0;

  fprintf(fp, "\n=== COMBAT RENDER SNAPSHOT #%d frame=%lu draws_total=%lu raw=%u comp=%u img=%u/%uMB data=%u/%uMB ===\n",
          g_dk.diag_snapshots_taken,
          (unsigned long)g_dk.frame_count,
          (unsigned long)g_dk.draw_count,
          g_dk.tex_alloc_raw,
          g_dk.tex_alloc_comp,
          (unsigned)(dkgles_img_used_bytes() >> 20),
          (unsigned)(dkgles_img_total_bytes() >> 20),
          (unsigned)(dkgles_data_used_bytes() >> 20),
          (unsigned)(dkgles_data_total_bytes() >> 20));

  /* Live Texture Format Summary (up to 64 buckets) */
  typedef struct {
    GLenum target;
    GLenum internal_fmt;
    DkImageFormat dk_fmt;
    uint8_t sw_etc2;
    uint8_t is_comp;
    uint8_t has_mip;
    uint8_t is_npot;
    uint32_t count;
    uint64_t bytes;
  } TexBucket;
  TexBucket buckets[64];
  int nb = 0;
  int n_live = 0;
  for (GLuint tid = 1; tid < DK_MAX_TEXTURES; tid++) {
    const DkGlesTexture *t = &g_dk.textures[tid];
    if (!t->used || !t->has_storage || t->is_buf_tex) continue;
    n_live++;
    uint8_t hm = (t->levels > 1) ? 1u : 0u;
    uint8_t np = diag_is_npot(t->width, t->height) ? 1u : 0u;
    int fi = -1;
    for (int i = 0; i < nb; i++) {
      if (buckets[i].target == t->target &&
          buckets[i].internal_fmt == t->internal_fmt &&
          buckets[i].dk_fmt == t->dk_fmt &&
          buckets[i].sw_etc2 == t->sw_etc2 &&
          buckets[i].is_comp == (uint8_t)t->is_compressed &&
          buckets[i].has_mip == hm &&
          buckets[i].is_npot == np) {
        fi = i;
        break;
      }
    }
    if (fi < 0 && nb < 64) {
      fi = nb++;
      buckets[fi].target = t->target;
      buckets[fi].internal_fmt = t->internal_fmt;
      buckets[fi].dk_fmt = t->dk_fmt;
      buckets[fi].sw_etc2 = t->sw_etc2;
      buckets[fi].is_comp = (uint8_t)t->is_compressed;
      buckets[fi].has_mip = hm;
      buckets[fi].is_npot = np;
      buckets[fi].count = 0;
      buckets[fi].bytes = 0;
    }
    if (fi >= 0) {
      buckets[fi].count++;
      buckets[fi].bytes += t->img_size;
    }
  }
  fprintf(fp, "-- Live Texture Format Summary (live=%d buckets=%d) --\n", n_live, nb);
  for (int i = 0; i < nb; i++) {
    fprintf(fp, "  tgt=0x%x gl=0x%x dk=%d sw=%u comp=%u mip=%u npot=%u cnt=%u mb=%.2f\n",
            (unsigned)buckets[i].target, (unsigned)buckets[i].internal_fmt,
            (int)buckets[i].dk_fmt, (unsigned)buckets[i].sw_etc2,
            (unsigned)buckets[i].is_comp, (unsigned)buckets[i].has_mip,
            (unsigned)buckets[i].is_npot, buckets[i].count,
            (double)buckets[i].bytes / (1024.0 * 1024.0));
  }

  /* Special/Flagged Live Textures (up to 80 lines) */
  fprintf(fp, "-- Flagged Live Textures (max 80) --\n");
  int n_flag = 0;
  for (GLuint tid = 1; tid < DK_MAX_TEXTURES && n_flag < 80; tid++) {
    const DkGlesTexture *t = &g_dk.textures[tid];
    if (!t->used || !t->has_storage || t->is_buf_tex) continue;
    int is_npot = diag_is_npot(t->width, t->height);
    uint16_t full_m = diag_full_mip_mask(t->levels);
    int part_mip = (t->levels > 1 && (t->uploaded_mip_mask & full_m) != full_m);
    if (!(t->is_compressed || t->target == GL_TEXTURE_CUBE_MAP ||
          t->target == GL_TEXTURE_3D || t->target == GL_TEXTURE_2D_ARRAY ||
          is_npot || t->swz_override_mask != 0 || t->desc_skip_srgb != 0 || part_mip)) {
      continue;
    }
    fprintf(fp, "  t=%u tgt=0x%x %dx%dx%d lv=%d(drop=%u) gl=0x%x dk=%d comp=%d sw=%u msk=0x%x/0x%x swzOvr=0x%x skipSrgb=%u npot=%d min=0x%x\n",
            tid, (unsigned)t->target, t->width, t->height, t->depth,
            t->levels, (unsigned)t->mip_drop, (unsigned)t->internal_fmt,
            (int)t->dk_fmt, t->is_compressed, (unsigned)t->sw_etc2,
            (unsigned)t->uploaded_mip_mask, (unsigned)full_m,
            (unsigned)t->swz_override_mask, (unsigned)t->desc_skip_srgb,
            is_npot, (unsigned)t->min_filter);
    n_flag++;
  }
  fprintf(fp, "-- Frame Draw Calls (max 450) --\n");
}

void dkgles_diag_end_frame(void) {
  if (!g_dk.diag_capture_active) return;
  uint32_t nd = g_dk.diag_frame_draws;
  int snap_id = g_dk.diag_snapshots_taken;
  if (g_dk.diag_fp) {
    fprintf(g_dk.diag_fp, "=== END SNAPSHOT #%d draws=%u ===\n", snap_id, nd);
    fclose_fake(g_dk.diag_fp);
    g_dk.diag_fp = NULL;
  }
  g_dk.diag_capture_active = 0;
  g_dk.diag_snapshots_taken++;
  g_dk.diag_last_snap_frame = g_dk.frame_count;
  g_dk.diag_last_snap_raw = g_dk.tex_alloc_raw;
  debugPrintf("[dkgles3/DIAG] combat snapshot #%d written (%u draws) -> logs/render_diag.log\n",
              snap_id, nd);
}

static void diag_log_draw(DkGlContext *ctx, GLenum mode, GLsizei count, GLsizei instances) {
  FILE *fp = g_dk.diag_fp;
  if (!fp || g_dk.diag_frame_draws >= 450u) return;
  uint32_t dnum = g_dk.diag_frame_draws++;
  if (!ctx || ctx->cur_program == 0 || ctx->cur_program >= DK_MAX_PROGRAMS) return;
  DkGlesProgram *p = &g_dk.programs[ctx->cur_program];
  if (!p->used || !p->vs || !p->fs) return;

  int a_mip_unup = 0, a_mip_lv1 = 0, a_vtx_unalign = 0, a_astc_nm = 0;
  int a_fbo_fb = 0, a_swz_ovr = 0, a_large_dyn = 0;

  fprintf(fp, "D#%03u fbo=%u(%dx%d) m=0x%x cnt=%d inst=%d prog=%u vs=%016llx fs=%016llx bl=%d dp=%d/%d cull=%d/%d",
          dnum, ctx->cur_draw_fbo, g_dk.rt_w, g_dk.rt_h, (unsigned)mode,
          (int)count, (int)instances, ctx->cur_program,
          (unsigned long long)p->vs->hash, (unsigned long long)p->fs->hash,
          g_dk.blend_enable[0], g_dk.depth_test, g_dk.depth_write,
          g_dk.cull_enable, (int)g_dk.cull_mode);

  DkGlesVao *vao = (ctx->cur_vao > 0 && ctx->cur_vao < DK_MAX_VAOS && g_dk.vaos[ctx->cur_vao].used)
                     ? &g_dk.vaos[ctx->cur_vao] : &ctx->default_vao;
  fprintf(fp, " vtx=[");
  int vfirst = 1;
  for (uint32_t i = 0; i < p->vs->num_attribs && i < DK_MAX_ATTRIBS; i++) {
    const DkPackAttr *pa = &p->vs->attribs[i];
    int uloc = (int)p->attr_user_loc[i];
    if (uloc < 0 || uloc >= DK_MAX_ATTRIBS) continue;
    const DkVtxAttrib *va = &vao->attribs[uloc];
    if (!va->enabled) continue;
    GLuint vbo = va->vbo;
    int stride = va->stride;
    uint32_t voff = (uint32_t)(uintptr_t)va->pointer;
    if (va->use_binding && va->binding_idx < DK_MAX_ATTRIBS) {
      const DkVtxBinding *vb_slot = &vao->bindings[va->binding_idx];
      vbo = vb_slot->vbo;
      stride = vb_slot->stride;
      voff = (uint32_t)vb_slot->offset + va->rel_offset;
    } else if (stride <= 0) {
      stride = (va->type == GL_UNSIGNED_INT_2_10_10_10_REV || va->type == GL_INT_2_10_10_10_REV)
                 ? 4 : (va->size * gl_type_bytes(va->type));
    }
    uint32_t m4 = voff & 3u;
    if (m4 != 0 || (stride & 3) != 0) a_vtx_unalign = 1;
    int large_dyn = 0;
    if (vbo > 0 && vbo < DK_MAX_BUFFERS && g_dk.buffers[vbo].used) {
      const DkGlesBuffer *vb = &g_dk.buffers[vbo];
      if (vb->update_count >= 2 && vb->size > 512u * 1024u) {
        large_dyn = 1;
        a_large_dyn = 1;
      }
    }
    fprintf(fp, "%s%u:%s:%dx%x:n%d:s%d:m%u:vbo=%u%s",
            vfirst ? "" : ",", pa->loc, pa->name, (int)va->size, (unsigned)va->type,
            (int)va->normalized, stride, m4, vbo, large_dyn ? ":DYN>512K" : "");
    vfirst = 0;
  }
  fprintf(fp, "]");

  DkGlesFbo *fb = (ctx->cur_draw_fbo > 0 && ctx->cur_draw_fbo < DK_MAX_FBOS &&
                   g_dk.fbos[ctx->cur_draw_fbo].used)
                    ? &g_dk.fbos[ctx->cur_draw_fbo] : NULL;
  fprintf(fp, " tex=[");
  int tfirst = 1;
  for (int stg = 1; stg >= 0; stg--) {
    const DkPackEntry *pe = (stg == 0) ? p->vs : p->fs;
    int *sunits = (stg == 0) ? p->vs_sampler_units : p->sampler_units;
    char sc = (stg == 0) ? 'V' : 'F';
    for (uint32_t i = 0; i < pe->num_samplers; i++) {
      uint32_t b = pe->samplers[i].binding;
      int unit = (b < DK_MAX_SAMPLERS_PER_SH) ? sunits[b] : 0;
      if (unit < 0 || unit >= DK_MAX_TEX_UNITS) unit = 0;
      GLuint glt = pe->samplers[i].gl_type;
      GLuint tid = (glt == 0x8DC2u) ? ctx->bound_tex_buffer[unit] :
                   (glt == GL_SAMPLER_CUBE) ? ctx->bound_tex_cube[unit] :
                   (glt == GL_SAMPLER_2D_ARRAY) ? ctx->bound_tex_2d_array[unit] :
                   (glt == GL_SAMPLER_3D) ? ctx->bound_tex_3d[unit] :
                   ctx->bound_tex_2d[unit];
      if (tid == 0 || tid >= DK_MAX_TEXTURES || !g_dk.textures[tid].used) {
        fprintf(fp, "%s%c%u:u%d:t%u(NONE)", tfirst ? "" : ",", sc, b, unit, tid);
        tfirst = 0;
        continue;
      }
      const DkGlesTexture *t = &g_dk.textures[tid];
      GLuint sid = ctx->bound_sampler[unit];
      GLenum eff_min = (sid > 0 && sid < DK_MAX_SAMPLER_OBJS && g_dk.samplers[sid].used)
                         ? g_dk.samplers[sid].min_filter : t->min_filter;
      GLenum eff_ws  = (sid > 0 && sid < DK_MAX_SAMPLER_OBJS && g_dk.samplers[sid].used)
                         ? g_dk.samplers[sid].wrap_s : t->wrap_s;
      GLenum eff_wt  = (sid > 0 && sid < DK_MAX_SAMPLER_OBJS && g_dk.samplers[sid].used)
                         ? g_dk.samplers[sid].wrap_t : t->wrap_t;
      if (diag_is_mipmapped(eff_min)) {
        if (t->levels == 1) a_mip_lv1 = 1;
        else if (t->levels > 1) {
          uint16_t fm = diag_full_mip_mask(t->levels);
          if ((t->uploaded_mip_mask & fm) != fm) a_mip_unup = 1;
        }
      }
      if (t->is_compressed) {
        uint32_t bw = 1, bh = 1, bpb = 4;
        dkgles_get_fmt_metrics(t->dk_fmt, &bw, &bh, &bpb);
        if ((bw > 1 && (t->width % (int)bw) != 0) || (bh > 1 && (t->height % (int)bh) != 0))
          a_astc_nm = 1;
      }
      if (fb) {
        for (int ci = 0; ci < DK_MAX_MRT; ci++) {
          if (!fb->color_is_rbo[ci] && fb->color_id[ci] == tid) a_fbo_fb = 1;
        }
        if (!fb->depth_is_rbo && fb->depth_id == tid) a_fbo_fb = 1;
      }
      if (t->swz_override_mask != 0) a_swz_ovr = 1;
      fprintf(fp, "%s%c%u:u%d:t%u(%dx%d lv=%d gl=0x%x dk=%d sw=%u msk=0x%x min=0x%x w=0x%x/0x%x)",
              tfirst ? "" : ",", sc, b, unit, tid, t->width, t->height, t->levels,
              (unsigned)t->internal_fmt, (int)t->dk_fmt, (unsigned)t->sw_etc2,
              (unsigned)t->uploaded_mip_mask, (unsigned)eff_min,
              (unsigned)eff_ws, (unsigned)eff_wt);
      tfirst = 0;
    }
  }
  fprintf(fp, "]");

  if (a_mip_unup || a_mip_lv1 || a_vtx_unalign || a_astc_nm || a_fbo_fb || a_swz_ovr || a_large_dyn) {
    fprintf(fp, " [ANOMALY:%s%s%s%s%s%s%s]",
            a_mip_unup ? " MIP_UNUPLOADED" : "",
            a_mip_lv1 ? " MIP_ON_LV1" : "",
            a_vtx_unalign ? " VTX_UNALIGN" : "",
            a_astc_nm ? " ASTC_NONMULT" : "",
            a_fbo_fb ? " FBO_FEEDBACK" : "",
            a_swz_ovr ? " SWZ_OVR" : "",
            a_large_dyn ? " LARGE_DYN_VBO" : "");
  }
  fputc('\n', fp);
}

static void probe_hex(FILE *fp, const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++) fprintf(fp, "%02x%s", p[i], (i + 1 < n) ? " " : "");
}

/* ---- 1-Shot Mini-RenderDoc Combat Frame Auditor ------------------------ */
#define AUDIT_W 320
#define AUDIT_H 180
#define AUDIT_RGB_SZ (AUDIT_W * AUDIT_H * 3)

static int      s_audit_done = 0;
static int      s_audit_active = 0;
static int      s_audit_prev_combat = 0;
static uint64_t s_audit_combat_enter = 0;
static FILE    *s_audit_fp = NULL;
static char     s_audit_fbuf[32768];
static uint8_t *s_audit_prev_rgb = NULL;
static uint8_t *s_audit_cur_rgb = NULL;
static int      s_audit_prev_valid = 0;
static GLuint   s_audit_fbo = 0;
static int      s_audit_draw_idx = 0;
static int      s_audit_diff_cnt = 0;
static int      s_audit_fb_dumps = 0;
static int      s_audit_tex_dumps = 0;

static void audit_save_ppm(const char *rel_name, const uint8_t *rgb, int w, int h) {
  if (!rgb || w <= 0 || h <= 0) return;
  char path[640];
  snprintf(path, sizeof(path), "%s/logs/%s", cp_game_root(), rel_name);
  FILE *pf = fopen_fake(path, "wb");
  if (!pf) return;
  fprintf(pf, "P6\n%d %d\n255\n", w, h);
  fwrite(rgb, 1, (size_t)w * (size_t)h * 3u, pf);
  fclose_fake(pf);
}

void dkgles_audit_begin_frame(void) {
  /* Disabled after Test #15 captured logs/frame_audit.txt and isolated the
   * upd=2 staging-ring vs data_pools shadow-desync bug (eliminates 1.9s hitch). */
  return;
  int in_c = g_bh3_in_combat_hud ? 1 : 0;
  if (in_c && !s_audit_prev_combat) {
    s_audit_combat_enter = g_dk.frame_count;
  }
  s_audit_prev_combat = in_c;

  if (s_audit_done || s_audit_active || !in_c) return;
  if (g_dk.frame_count < s_audit_combat_enter + 240u) return;

  s_audit_prev_rgb = (uint8_t *)calloc(AUDIT_RGB_SZ, 1);
  s_audit_cur_rgb  = (uint8_t *)calloc(AUDIT_RGB_SZ, 1);
  if (!s_audit_prev_rgb || !s_audit_cur_rgb) {
    free(s_audit_prev_rgb); s_audit_prev_rgb = NULL;
    free(s_audit_cur_rgb);  s_audit_cur_rgb = NULL;
    s_audit_done = 1;
    return;
  }
  char path[640];
  snprintf(path, sizeof(path), "%s/logs/frame_audit.txt", cp_game_root());
  s_audit_fp = fopen_fake(path, "wb");
  if (!s_audit_fp) {
    free(s_audit_prev_rgb); s_audit_prev_rgb = NULL;
    free(s_audit_cur_rgb);  s_audit_cur_rgb = NULL;
    s_audit_done = 1;
    return;
  }
  setvbuf(s_audit_fp, s_audit_fbuf, _IOFBF, sizeof(s_audit_fbuf));
  s_audit_active = 1;
  s_audit_prev_valid = 0;
  s_audit_fbo = 0;
  s_audit_draw_idx = 0;
  s_audit_diff_cnt = 0;
  s_audit_fb_dumps = 0;
  s_audit_tex_dumps = 0;
  fprintf(s_audit_fp, "=== FRAME AUDIT START frame=%lu img=%u/%uMB data=%u/%uMB ===\n",
          (unsigned long)g_dk.frame_count,
          (unsigned)(dkgles_img_used_bytes() >> 20), (unsigned)(dkgles_img_total_bytes() >> 20),
          (unsigned)(dkgles_data_used_bytes() >> 20), (unsigned)(dkgles_data_total_bytes() >> 20));
  debugPrintf("[dkgles3/AUDIT] started 1-shot combat frame audit at frame=%lu\n",
              (unsigned long)g_dk.frame_count);
}

void dkgles_audit_end_frame(void) {
  if (!s_audit_active) return;
  if (s_audit_prev_valid && s_audit_prev_rgb) {
    audit_save_ppm("audit_final.ppm", s_audit_prev_rgb, AUDIT_W, AUDIT_H);
  }
  if (s_audit_fp) {
    fprintf(s_audit_fp, "=== FRAME AUDIT END frame=%lu fbo=%u draws=%d diffs=%d fb_dumps=%d tex_dumps=%d ===\n",
            (unsigned long)g_dk.frame_count, s_audit_fbo, s_audit_draw_idx,
            s_audit_diff_cnt, s_audit_fb_dumps, s_audit_tex_dumps);
    fclose_fake(s_audit_fp);
    s_audit_fp = NULL;
  }
  free(s_audit_prev_rgb); s_audit_prev_rgb = NULL;
  free(s_audit_cur_rgb);  s_audit_cur_rgb = NULL;
  s_audit_active = 0;
  s_audit_done = 1;
  debugPrintf("[dkgles3/AUDIT] complete (fbo=%u draws=%d diffs=%d fb_dumps=%d tex_dumps=%d) -> logs/frame_audit.txt\n",
              s_audit_fbo, s_audit_draw_idx, s_audit_diff_cnt, s_audit_fb_dumps, s_audit_tex_dumps);
}

static int audit_read_fbo_rgb320(GLuint fbo_id, uint8_t *out_rgb) {
  if (!out_rgb || fbo_id == 0) return 0;
  dkgles_flush_midframe();
  int sw = 0, sh = 0;
  DkImageFormat src_fmt = DkImageFormat_RGBA8_Unorm;
  DkImageView sv_tmp;
  const DkImageView *sv = dkgles_get_read_fbo_color_view(fbo_id, &sv_tmp, &sw, &sh, &src_fmt);
  if (!sv || sw != 1280 || sh != 720) return 0;
  uint32_t bw = 1, bh = 1, gpu_bpp = 4;
  dkgles_get_fmt_metrics(src_fmt, &bw, &bh, &gpu_bpp);
  if (gpu_bpp != 2u && gpu_bpp != 4u && gpu_bpp != 8u && gpu_bpp != 16u) return 0;

  /* Read 1280x720 in 4 strips of 1280x180 (<= 3.68 MB even for RGBA32F) */
  const int strip_h = 180;
  uint32_t strip_bytes = 1280u * (uint32_t)strip_h * gpu_bpp;
  if (strip_bytes > DK_STAGING_SIZE - 4096u) return 0;

  for (int strip = 0; strip < 4; strip++) {
    int y0 = strip * strip_h;
    DkStageAlloc st = dkgles_staging_alloc(strip_bytes, 256);
    if (!st.cpu) return 0;
    DkImageRect sr = { 0, (uint32_t)y0, 0, 1280u, (uint32_t)strip_h, 1 };
    DkCopyBuf dst = { st.gpu, 0, 0 };
    dkgles_barrier(DkBarrier_Full, DkInvalidateFlags_L2Cache | DkInvalidateFlags_Image);
    dkCmdBufCopyImageToBuffer(g_dk.cmdbuf, sv, &sr, &dst, 0);
    dkgles_flush_midframe();

    const uint8_t *px = (const uint8_t *)st.cpu;
    for (int y = 0; y < strip_h; y += 4) {
      int oy = (AUDIT_H - 1) - ((y0 + y) >> 2);
      if (oy < 0 || oy >= AUDIT_H) continue;
      uint8_t *drow = out_rgb + (size_t)oy * (size_t)AUDIT_W * 3u;
      const uint8_t *srow = px + (size_t)y * 1280u * (size_t)gpu_bpp;
      for (int x = 0; x < 1280; x += 4) {
        int ox = x >> 2;
        uint8_t r = 0, g = 0, b = 0;
        const uint8_t *q = srow + (size_t)x * (size_t)gpu_bpp;
        if (src_fmt == DkImageFormat_RGBA16_Float) {
          uint16_t h[3]; memcpy(h, q, 6);
          r = rp_f32_to_u8(rp_f16_to_f32(h[0]));
          g = rp_f32_to_u8(rp_f16_to_f32(h[1]));
          b = rp_f32_to_u8(rp_f16_to_f32(h[2]));
        } else if (src_fmt == DkImageFormat_RGBA32_Float) {
          float f[3]; memcpy(f, q, 12);
          r = rp_f32_to_u8(f[0]);
          g = rp_f32_to_u8(f[1]);
          b = rp_f32_to_u8(f[2]);
        } else if (src_fmt == DkImageFormat_RG11B10_Float) {
          uint32_t pk; memcpy(&pk, q, 4);
          r = rp_f32_to_u8(rp_uf11_to_f32(pk & 0x7FFu));
          g = rp_f32_to_u8(rp_uf11_to_f32((pk >> 11) & 0x7FFu));
          b = rp_f32_to_u8(rp_uf10_to_f32((pk >> 22) & 0x3FFu));
        } else if (src_fmt == DkImageFormat_BGR565_Unorm) {
          uint16_t v565; memcpy(&v565, q, 2);
          r = (uint8_t)(((v565 >> 11) & 31u) * 255u / 31u);
          g = (uint8_t)(((v565 >> 5) & 63u) * 255u / 63u);
          b = (uint8_t)((v565 & 31u) * 255u / 31u);
        } else {
          r = q[0]; g = q[1]; b = q[2];
        }
        drow[ox * 3 + 0] = r;
        drow[ox * 3 + 1] = g;
        drow[ox * 3 + 2] = b;
      }
    }
  }
  return 1;
}

static void audit_on_clear_color(DkGlContext *ctx) {
  if (!__builtin_expect(s_audit_active && !s_audit_prev_valid && ctx && ctx->cur_draw_fbo > 0, 0))
    return;
  if (g_dk.rt_w != 1280 || g_dk.rt_h != 720) return;
  if (ctx->cur_draw_fbo >= DK_MAX_FBOS || !g_dk.fbos[ctx->cur_draw_fbo].used) return;
  if (g_dk.fbos[ctx->cur_draw_fbo].depth_id == 0) return;
  if (s_audit_fbo != 0 && ctx->cur_draw_fbo != s_audit_fbo) return;
  if (audit_read_fbo_rgb320(ctx->cur_draw_fbo, s_audit_prev_rgb)) {
    s_audit_fbo = ctx->cur_draw_fbo;
    s_audit_prev_valid = 1;
    if (s_audit_fp) {
      fprintf(s_audit_fp, "CLEAR fbo=%u (seeded before snapshot)\n", ctx->cur_draw_fbo);
    }
  }
}

static int audit_verify_gpu_desc(const DkGlesTexture *t, uint32_t *out_bad_dw,
                                 uint32_t *out_exp_dw, uint32_t *out_got_dw) {
  if (out_bad_dw) *out_bad_dw = 0;
  if (out_exp_dw) *out_exp_dw = 0;
  if (out_got_dw) *out_got_dw = 0;
  if (!t || t->desc_idx >= DK_MAX_IMG_DESCS) return -1;
  DkImageView sv = t->dk_view;
  if (t->desc_skip_srgb) {
    sv.format = dkgles_strip_srgb_fmt(t->dk_fmt);
  }
  DkImageDescriptor exp_desc;
  dkImageDescriptorInitialize(&exp_desc, &sv, false, false);
  DkStageAlloc st = dkgles_staging_alloc(64, 64);
  if (!st.cpu) return -1;
  DkGpuAddr src = g_dk.data_pools[0].gpu_base + g_dk.img_desc_off +
                  (uint64_t)t->desc_idx * (uint64_t)sizeof(DkImageDescriptor);
  dkgles_barrier(DkBarrier_Full, DkInvalidateFlags_L2Cache | DkInvalidateFlags_Descriptors);
  dkCmdBufCopyBuffer(g_dk.cmdbuf, src, st.gpu, (uint32_t)sizeof(DkImageDescriptor));
  dkgles_flush_midframe();
  if (memcmp(st.cpu, &exp_desc, sizeof(DkImageDescriptor)) == 0) {
    return 1;
  }
  const uint32_t *ew = (const uint32_t *)&exp_desc;
  const uint32_t *gw = (const uint32_t *)st.cpu;
  size_t nw = sizeof(DkImageDescriptor) / 4u;
  for (size_t i = 0; i < nw; i++) {
    if (ew[i] != gw[i]) {
      if (out_bad_dw) *out_bad_dw = (uint32_t)i;
      if (out_exp_dw) *out_exp_dw = ew[i];
      if (out_got_dw) *out_got_dw = gw[i];
      break;
    }
  }
  return 0;
}

static void audit_read_attrib_f4(const uint8_t *vp, GLint sz, GLenum type, GLboolean norm, float out[4]) {
  out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
  for (int c = 0; c < sz && c < 4; c++) {
    float fv = 0.0f;
    if (type == GL_FLOAT) {
      memcpy(&fv, vp + c * 4, 4);
    } else if (type == GL_HALF_FLOAT || type == 0x8D61u) {
      uint16_t h; memcpy(&h, vp + c * 2, 2);
      fv = rp_f16_to_f32(h);
    } else if (type == GL_UNSIGNED_BYTE) {
      fv = norm ? ((float)vp[c] / 255.0f) : (float)vp[c];
    } else if (type == GL_BYTE) {
      int8_t b = (int8_t)vp[c];
      fv = norm ? ((float)b / 127.0f) : (float)b;
    } else if (type == GL_SHORT) {
      int16_t s; memcpy(&s, vp + c * 2, 2);
      fv = norm ? ((float)s / 32767.0f) : (float)s;
    } else if (type == GL_UNSIGNED_SHORT) {
      uint16_t u; memcpy(&u, vp + c * 2, 2);
      fv = norm ? ((float)u / 65535.0f) : (float)u;
    }
    out[c] = fv;
  }
}

static void audit_on_draw_indexed(DkGlContext *ctx, GLenum mode, GLsizei count,
                                  GLenum idx_type, uint32_t esz, uint32_t first_idx,
                                  GLint basevertex, DkGlesBuffer *ib, const uint8_t *cpu_idx) {
  if (!s_audit_active || !s_audit_fp || !ctx) return;
  if (ctx->cur_draw_fbo == 0 || ctx->cur_draw_fbo >= DK_MAX_FBOS || !g_dk.fbos[ctx->cur_draw_fbo].used)
    return;
  if (g_dk.rt_w != 1280 || g_dk.rt_h != 720 || count < 1000) return;
  if (g_dk.fbos[ctx->cur_draw_fbo].depth_id == 0) return;
  if (s_audit_fbo == 0) {
    s_audit_fbo = ctx->cur_draw_fbo;
  } else if (ctx->cur_draw_fbo != s_audit_fbo) {
    return;
  }
  if (ctx->cur_program == 0 || ctx->cur_program >= DK_MAX_PROGRAMS) return;
  DkGlesProgram *p = &g_dk.programs[ctx->cur_program];
  if (!p->used || !p->vs || !p->fs) return;

  int di = s_audit_draw_idx++;
  DkGlesVao *vao = (ctx->cur_vao > 0 && ctx->cur_vao < DK_MAX_VAOS && g_dk.vaos[ctx->cur_vao].used)
                     ? &g_dk.vaos[ctx->cur_vao] : &ctx->default_vao;

  /* 1. Full CPU index scan */
  const uint8_t *ib_ptr = cpu_idx;
  uint32_t ib_avail = 0;
  if (ib && ib->used) {
    if (ib->cpu_shadow && (uint64_t)(first_idx + 1u) * esz <= ib->size) {
      ib_ptr = ib->cpu_shadow + (size_t)first_idx * esz;
      ib_avail = (ib->size - first_idx * esz) / esz;
    } else if (ib->gpu_off != UINT32_MAX && ib->gpu_pool < DK_MAX_DATA_POOLS &&
               g_dk.data_pools[ib->gpu_pool].cpu_base &&
               (uint64_t)(first_idx + 1u) * esz <= ib->size) {
      ib_ptr = (const uint8_t *)g_dk.data_pools[ib->gpu_pool].cpu_base + ib->gpu_off + (size_t)first_idx * esz;
      ib_avail = (ib->size - first_idx * esz) / esz;
    }
  } else if (ib_ptr) {
    ib_avail = (uint32_t)count;
  }

  uint32_t scan_n = (ib_avail < (uint32_t)count) ? ib_avail : (uint32_t)count;
  uint32_t min_idx = 0, max_idx = 0;
  if (ib_ptr && scan_n > 0) {
    min_idx = UINT32_MAX;
    for (uint32_t i = 0; i < scan_n; i++) {
      uint32_t v = (esz == 1) ? ib_ptr[i]
                 : (esz == 2) ? ((const uint16_t *)ib_ptr)[i]
                              : ((const uint32_t *)ib_ptr)[i];
      if (v < min_idx) min_idx = v;
      if (v > max_idx) max_idx = v;
    }
  }

  /* 2. Full CPU vertex scan for in_POSITION0 & in_TEXCOORD0 + f16 check */
  float pmin[3] = { 0, 0, 0 }, pmax[3] = { 0, 0, 0 };
  float umin[2] = { 0, 0 }, umax[2] = { 0, 0 };
  int have_p = 0, have_u = 0, has_f16 = 0;
  uint32_t nan_pos = 0, huge_pos = 0, nan_uv = 0, huge_uv = 0, oob_cnt = 0;

  for (uint32_t ai = 0; ai < p->vs->num_attribs && ai < DK_MAX_ATTRIBS; ai++) {
    const DkPackAttr *pa = &p->vs->attribs[ai];
    int uloc = (int)p->attr_user_loc[ai];
    if (uloc < 0 || uloc >= DK_MAX_ATTRIBS) continue;
    const DkVtxAttrib *va = &vao->attribs[uloc];
    if (!va->enabled) continue;
    if (va->type == GL_HALF_FLOAT || va->type == 0x8D61u) has_f16 = 1;
    int is_pos = (strcmp(pa->name, "in_POSITION0") == 0);
    int is_uv0 = (strcmp(pa->name, "in_TEXCOORD0") == 0);
    if (!is_pos && !is_uv0) continue;
    if (!ib_ptr || scan_n == 0) continue;

    GLuint vbo = va->vbo;
    int stride = va->stride;
    uint32_t voff = (uint32_t)(uintptr_t)va->pointer;
    if (va->use_binding && va->binding_idx < DK_MAX_ATTRIBS) {
      const DkVtxBinding *vbn = &vao->bindings[va->binding_idx];
      vbo = vbn->vbo;
      stride = vbn->stride;
      voff = (uint32_t)vbn->offset + va->rel_offset;
    } else if (stride <= 0) {
      stride = (va->type == GL_UNSIGNED_INT_2_10_10_10_REV || va->type == GL_INT_2_10_10_10_REV)
                 ? 4 : (va->size * gl_type_bytes(va->type));
    }
    if (stride <= 0) continue;
    const DkGlesBuffer *vb = (vbo > 0 && vbo < DK_MAX_BUFFERS && g_dk.buffers[vbo].used)
                               ? &g_dk.buffers[vbo] : NULL;
    const uint8_t *vbase = NULL;
    uint32_t vb_sz = 0;
    if (vb) {
      vb_sz = vb->size;
      if (vb->cpu_shadow) vbase = vb->cpu_shadow;
      else if (vb->gpu_off != UINT32_MAX && vb->gpu_pool < DK_MAX_DATA_POOLS &&
               g_dk.data_pools[vb->gpu_pool].cpu_base) {
        vbase = (const uint8_t *)g_dk.data_pools[vb->gpu_pool].cpu_base + vb->gpu_off;
      }
    }
    if (!vbase) continue;

    int ebytes = gl_type_bytes(va->type);
    uint64_t vsz_need = (uint64_t)(va->size * ebytes);
    for (uint32_t i = 0; i < scan_n; i++) {
      uint32_t iv = (esz == 1) ? ib_ptr[i]
                  : (esz == 2) ? ((const uint16_t *)ib_ptr)[i]
                               : ((const uint32_t *)ib_ptr)[i];
      int64_t ridx = (int64_t)iv + (int64_t)basevertex;
      if (ridx < 0) { oob_cnt++; continue; }
      uint64_t off = (uint64_t)voff + (uint64_t)ridx * (uint64_t)stride;
      if (off + vsz_need > vb_sz) { oob_cnt++; continue; }
      float fv[4];
      audit_read_attrib_f4(vbase + off, va->size, va->type, va->normalized, fv);
      if (is_pos) {
        if (!isfinite(fv[0]) || !isfinite(fv[1]) || !isfinite(fv[2])) {
          nan_pos++;
        } else {
          if (fabsf(fv[0]) > 5000.0f || fabsf(fv[1]) > 5000.0f || fabsf(fv[2]) > 5000.0f) huge_pos++;
          if (!have_p) {
            pmin[0] = pmax[0] = fv[0]; pmin[1] = pmax[1] = fv[1]; pmin[2] = pmax[2] = fv[2];
            have_p = 1;
          } else {
            for (int c = 0; c < 3; c++) {
              if (fv[c] < pmin[c]) pmin[c] = fv[c];
              if (fv[c] > pmax[c]) pmax[c] = fv[c];
            }
          }
        }
      } else if (is_uv0) {
        if (!isfinite(fv[0]) || !isfinite(fv[1])) {
          nan_uv++;
        } else {
          if (fabsf(fv[0]) > 50.0f || fabsf(fv[1]) > 50.0f) huge_uv++;
          if (!have_u) {
            umin[0] = umax[0] = fv[0]; umin[1] = umax[1] = fv[1];
            have_u = 1;
          } else {
            for (int c = 0; c < 2; c++) {
              if (fv[c] < umin[c]) umin[c] = fv[c];
              if (fv[c] > umax[c]) umax[c] = fv[c];
            }
          }
        }
      }
    }
  }

  /* 3. Per-draw framebuffer pixel diff for count >= 3000 (first 32 draws) */
  uint32_t chg_px = 0, mag_px = 0, moire = 0;
  int bx0 = AUDIT_W, by0 = AUDIT_H, bx1 = -1, by1 = -1;
  uint32_t mr = 0, mg = 0, mb = 0;
  int did_diff = 0;
  int had_prev = s_audit_prev_valid;

  if (count >= 3000 && s_audit_diff_cnt < 32 && s_audit_cur_rgb && s_audit_prev_rgb) {
    if (audit_read_fbo_rgb320(s_audit_fbo, s_audit_cur_rgb)) {
      did_diff = 1;
      s_audit_diff_cnt++;
      if (had_prev) {
        uint64_t sr = 0, sg = 0, sb = 0;
        for (int y = 0; y < AUDIT_H; y++) {
          for (int x = 0; x < AUDIT_W; x++) {
            size_t pi = ((size_t)y * AUDIT_W + (size_t)x) * 3u;
            int r = s_audit_cur_rgb[pi + 0];
            int g = s_audit_cur_rgb[pi + 1];
            int b = s_audit_cur_rgb[pi + 2];
            int dr = r - (int)s_audit_prev_rgb[pi + 0]; if (dr < 0) dr = -dr;
            int dg = g - (int)s_audit_prev_rgb[pi + 1]; if (dg < 0) dg = -dg;
            int db = b - (int)s_audit_prev_rgb[pi + 2]; if (db < 0) db = -db;
            if (dr + dg + db > 15) {
              chg_px++;
              sr += (uint64_t)r; sg += (uint64_t)g; sb += (uint64_t)b;
              if (x < bx0) bx0 = x;
              if (x > bx1) bx1 = x;
              if (y < by0) by0 = y;
              if (y > by1) by1 = y;
              if (r > 150 && g < 85 && b > 110) mag_px++;
              if (x > 0) {
                int dl = abs(r - (int)s_audit_cur_rgb[pi - 3]) +
                         abs(g - (int)s_audit_cur_rgb[pi - 2]) +
                         abs(b - (int)s_audit_cur_rgb[pi - 1]);
                moire += (uint32_t)dl;
              }
              if (y > 0) {
                size_t pu = pi - (size_t)AUDIT_W * 3u;
                int du = abs(r - (int)s_audit_cur_rgb[pu + 0]) +
                         abs(g - (int)s_audit_cur_rgb[pu + 1]) +
                         abs(b - (int)s_audit_cur_rgb[pu + 2]);
                moire += (uint32_t)du;
              }
            }
          }
        }
        if (chg_px > 0) {
          mr = (uint32_t)(sr / chg_px);
          mg = (uint32_t)(sg / chg_px);
          mb = (uint32_t)(sb / chg_px);
        }
      }
    }
  }

  fprintf(s_audit_fp,
          "D#%02d prog=%u vs=%016llx fs=%016llx cnt=%d ibo=%u idx=[%u..%u] chg=%u mag=%u moire=%u bbox=(%d,%d..%d,%d) rgb=(%u,%u,%u) pos=[%.1f..%.1f,%.1f..%.1f,%.1f..%.1f] nanP=%u hugeP=%u uv=[%.2f..%.2f,%.2f..%.2f] nanU=%u hugeU=%u oob=%u f16=%d%s\n",
          di, ctx->cur_program,
          (unsigned long long)p->vs->hash, (unsigned long long)p->fs->hash,
          (int)count, vao->ibo, min_idx, max_idx,
          chg_px, mag_px, moire,
          (bx1 >= 0) ? bx0 : 0, (by1 >= 0) ? by0 : 0, (bx1 >= 0) ? bx1 : 0, (by1 >= 0) ? by1 : 0,
          mr, mg, mb,
          pmin[0], pmax[0], pmin[1], pmax[1], pmin[2], pmax[2], nan_pos, huge_pos,
          umin[0], umax[0], umin[1], umax[1], nan_uv, huge_uv, oob_cnt, has_f16,
          (did_diff && !had_prev) ? " [SEED]" : "");

  /* 4. Detailed dump for suspicious draws */
  int suspicious = (nan_pos > 0 || huge_pos > 0 || huge_uv > 0 || oob_cnt > 0 ||
                    (did_diff && had_prev && (mag_px >= 150u || moire >= 250000u || chg_px >= 10000u)));
  if (suspicious && s_audit_fb_dumps < 6) {
    s_audit_fb_dumps++;
    char ppm_name[128];
    if (did_diff && had_prev) {
      snprintf(ppm_name, sizeof(ppm_name), "audit_d%02d_before.ppm", di);
      audit_save_ppm(ppm_name, s_audit_prev_rgb, AUDIT_W, AUDIT_H);
      snprintf(ppm_name, sizeof(ppm_name), "audit_d%02d_after.ppm", di);
      audit_save_ppm(ppm_name, s_audit_cur_rgb, AUDIT_W, AUDIT_H);
      fprintf(s_audit_fp, "  [DUMP] saved audit_d%02d_before.ppm & audit_d%02d_after.ppm\n", di, di);
    }
    fprintf(s_audit_fp, "  state: mode=0x%x idx_type=0x%x first=%u basev=%d vao=%u cull=%d/%d ff=0x%x\n",
            (unsigned)mode, (unsigned)idx_type, first_idx, (int)basevertex,
            ctx->cur_vao, g_dk.cull_enable, (int)g_dk.cull_mode, (unsigned)g_dk.front_face);

    for (uint32_t ai = 0; ai < p->vs->num_attribs && ai < DK_MAX_ATTRIBS; ai++) {
      const DkPackAttr *pa = &p->vs->attribs[ai];
      int uloc = (int)p->attr_user_loc[ai];
      if (uloc < 0 || uloc >= DK_MAX_ATTRIBS) continue;
      const DkVtxAttrib *va = &vao->attribs[uloc];
      if (!va->enabled) continue;
      GLuint vbo = va->vbo;
      int stride = va->stride;
      uint32_t voff = (uint32_t)(uintptr_t)va->pointer;
      if (va->use_binding && va->binding_idx < DK_MAX_ATTRIBS) {
        const DkVtxBinding *vbn = &vao->bindings[va->binding_idx];
        vbo = vbn->vbo; stride = vbn->stride; voff = (uint32_t)vbn->offset + va->rel_offset;
      } else if (stride <= 0) {
        stride = (va->type == GL_UNSIGNED_INT_2_10_10_10_REV || va->type == GL_INT_2_10_10_10_REV)
                   ? 4 : (va->size * gl_type_bytes(va->type));
      }
      const DkGlesBuffer *vb = (vbo > 0 && vbo < DK_MAX_BUFFERS && g_dk.buffers[vbo].used)
                                 ? &g_dk.buffers[vbo] : NULL;
      fprintf(s_audit_fp, "  attr loc=%u %s uloc=%d vbo=%u vb_sz=%u upd=%u pool=%u gpu_off=0x%x voff=%u stride=%d sz=%d type=0x%x norm=%d\n",
              pa->loc, pa->name, uloc, vbo, vb ? vb->size : 0u, vb ? vb->update_count : 0u,
              vb ? (unsigned)vb->gpu_pool : 0u, vb ? vb->gpu_off : 0u,
              voff, stride, (int)va->size, (unsigned)va->type, (int)va->normalized);
    }

    if (p->vs_ubo) {
      static const char *const kVsK[] = {
        "hlslcc_mtx4x4unity_ObjectToWorld", "hlslcc_mtx4x4unity_MatrixVP", "_MainTex_ST"
      };
      for (uint32_t i = 0; i < p->vs->num_uniforms; i++) {
        const DkPackUniform *u = &p->vs->uniforms[i];
        for (size_t k = 0; k < sizeof(kVsK) / sizeof(kVsK[0]); k++) {
          if (strcmp(u->name, kVsK[k]) != 0) continue;
          uint32_t ncnt = (u->count > 4) ? 4 : (u->count > 0 ? u->count : 1);
          fprintf(s_audit_fp, "  vs_uni %s:", u->name);
          for (uint32_t e = 0; e < ncnt; e++) {
            uint32_t o = u->offset + e * (u->stride ? u->stride : 16u);
            if (o + 16 <= p->vs_ubo_cap) {
              float v[4]; memcpy(v, p->vs_ubo + o, 16);
              fprintf(s_audit_fp, " (%.3f,%.3f,%.3f,%.3f)", v[0], v[1], v[2], v[3]);
            }
          }
          fprintf(s_audit_fp, "\n");
        }
      }
    }
    if (p->fs_ubo) {
      for (uint32_t i = 0; i < p->fs->num_uniforms; i++) {
        const DkPackUniform *u = &p->fs->uniforms[i];
        if (strcmp(u->name, "_Color") == 0 && u->offset + 16 <= p->fs_ubo_cap) {
          float v[4]; memcpy(v, p->fs_ubo + u->offset, 16);
          fprintf(s_audit_fp, "  fs_uni _Color: (%.3f,%.3f,%.3f,%.3f)\n", v[0], v[1], v[2], v[3]);
        }
      }
    }

    for (uint32_t i = 0; i < p->fs->num_samplers; i++) {
      uint32_t b = p->fs->samplers[i].binding;
      int unit = (b < DK_MAX_SAMPLERS_PER_SH) ? p->sampler_units[b] : 0;
      if (unit < 0 || unit >= DK_MAX_TEX_UNITS) unit = 0;
      GLuint glt = p->fs->samplers[i].gl_type;
      GLuint tid = (glt == 0x8DC2u) ? ctx->bound_tex_buffer[unit] :
                   (glt == GL_SAMPLER_CUBE) ? ctx->bound_tex_cube[unit] :
                   (glt == GL_SAMPLER_2D_ARRAY) ? ctx->bound_tex_2d_array[unit] :
                   (glt == GL_SAMPLER_3D) ? ctx->bound_tex_3d[unit] :
                   ctx->bound_tex_2d[unit];
      if (tid == 0 || tid >= DK_MAX_TEXTURES || !g_dk.textures[tid].used) {
        fprintf(s_audit_fp, "  tex b=%u %s u=%d t=%u (NONE)\n", b, p->fs->samplers[i].name, unit, tid);
        continue;
      }
      const DkGlesTexture *t = &g_dk.textures[tid];
      GLuint sid = ctx->bound_sampler[unit];
      const DkGlesSamplerObj *so = (sid > 0 && sid < DK_MAX_SAMPLER_OBJS && g_dk.samplers[sid].used)
                                     ? &g_dk.samplers[sid] : NULL;
      GLenum eff_ws  = so ? so->wrap_s : t->wrap_s;
      GLenum eff_wt  = so ? so->wrap_t : t->wrap_t;
      GLenum eff_min = so ? so->min_filter : t->min_filter;
      GLenum eff_mag = so ? so->mag_filter : t->mag_filter;

      uint32_t bad_dw = 0, exp_dw = 0, got_dw = 0;
      int desc_ok = audit_verify_gpu_desc(t, &bad_dw, &exp_dw, &got_dw);
      fprintf(s_audit_fp,
              "  tex b=%u %s u=%d t=%u %dx%d lv=%d gl=0x%x dk=%d sw=%u pool=%u off=0x%x sz=%u swz=[%d,%d,%d,%d] w=0x%x/0x%x f=0x%x/0x%x desc_ok=%d",
              b, p->fs->samplers[i].name, unit, tid, t->width, t->height, t->levels,
              (unsigned)t->internal_fmt, (int)t->dk_fmt, (unsigned)t->sw_etc2,
              (unsigned)t->img_pool, t->img_off, t->img_size,
              (int)t->dk_view.swizzle[0], (int)t->dk_view.swizzle[1],
              (int)t->dk_view.swizzle[2], (int)t->dk_view.swizzle[3],
              (unsigned)eff_ws, (unsigned)eff_wt, (unsigned)eff_min, (unsigned)eff_mag,
              desc_ok);
      if (desc_ok == 0) {
        fprintf(s_audit_fp, " [MISMATCH dw=%u exp=0x%08x got=0x%08x]", bad_dw, exp_dw, got_dw);
      }
      fputc('\n', s_audit_fp);

      if (t->has_storage && t->target == GL_TEXTURE_2D && t->width >= 64 && t->height >= 64 &&
          s_audit_tex_dumps < 12) {
        if (t->dk_fmt == DkImageFormat_RGBA8_Unorm ||
            t->dk_fmt == DkImageFormat_RGBA8_Unorm_sRGB ||
            t->dk_fmt == DkImageFormat_BGR565_Unorm) {
          uint32_t bpp = (t->dk_fmt == DkImageFormat_BGR565_Unorm) ? 2u : 4u;
          uint32_t bytes = (uint32_t)t->width * (uint32_t)t->height * bpp;
          if (bytes <= DK_STAGING_SIZE - 4096u) {
            dkgles_flush_midframe();
            DkStageAlloc st = dkgles_staging_alloc(bytes, 256);
            if (st.cpu) {
              DkImageView sv;
              dkImageViewDefaults(&sv, &t->dk_img);
              sv.mipLevelOffset = 0;
              sv.mipLevelCount = 1;
              DkImageRect sr = { 0, 0, 0, (uint32_t)t->width, (uint32_t)t->height, 1 };
              DkCopyBuf dst = { st.gpu, 0, 0 };
              dkgles_barrier(DkBarrier_Full, DkInvalidateFlags_L2Cache | DkInvalidateFlags_Image);
              dkCmdBufCopyImageToBuffer(g_dk.cmdbuf, &sv, &sr, &dst, 0);
              dkgles_flush_midframe();
              const uint8_t *px = (const uint8_t *)st.cpu;
              int step = (t->width > 256) ? (t->width / 256) : 1;
              int ow = (t->width + step - 1) / step;
              int oh = (t->height + step - 1) / step;
              uint8_t *rgb = (uint8_t *)malloc((size_t)ow * (size_t)oh * 3u);
              if (rgb) {
                size_t op = 0;
                for (int y = 0; y < t->height; y += step) {
                  for (int x = 0; x < t->width; x += step) {
                    if (t->dk_fmt == DkImageFormat_BGR565_Unorm) {
                      uint16_t v565 = 0;
                      memcpy(&v565, px + ((size_t)y * (size_t)t->width + (size_t)x) * 2u, 2);
                      rgb[op++] = (uint8_t)(((v565 >> 11) & 31u) * 255u / 31u);
                      rgb[op++] = (uint8_t)(((v565 >> 5) & 63u) * 255u / 63u);
                      rgb[op++] = (uint8_t)((v565 & 31u) * 255u / 31u);
                    } else {
                      const uint8_t *q = px + ((size_t)y * (size_t)t->width + (size_t)x) * 4u;
                      rgb[op++] = q[0]; rgb[op++] = q[1]; rgb[op++] = q[2];
                    }
                  }
                }
                char tname[128];
                snprintf(tname, sizeof(tname), "audit_d%02d_b%u_t%u.ppm", di, b, tid);
                audit_save_ppm(tname, rgb, ow, oh);
                fprintf(s_audit_fp, "    ppm: logs/%s (%dx%d step=%d)\n", tname, ow, oh, step);
                s_audit_tex_dumps++;
                free(rgb);
              }
            }
          }
        } else if (t->is_compressed) {
          fprintf(s_audit_fp, "    astc_raw_head: ");
          probe_hex(s_audit_fp, t->probe_raw_head, 16);
          fputc('\n', s_audit_fp);
        }
      }
    }
  }

  if (did_diff) {
    memcpy(s_audit_prev_rgb, s_audit_cur_rgb, AUDIT_RGB_SZ);
    s_audit_prev_valid = 1;
  }
}

static void do_draw_indexed_locked(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                   GLsizei instances, GLint basevertex) {
  DkGlContext *ctx = dkgles_cur_ctx();
  if (count <= 0 || instances <= 0) return;
  uint64_t dt0 = armGetSystemTick();
  if (g_dk.frame_active && (g_dk.staging_head > DK_STAGING_SIZE - (768u * 1024u) ||
                            g_dk.gpfifo_est >= DK_MAX_GPFIFO_EST))
    dkgles_flush_midframe();
  uint32_t esz = 2;
  DkIdxFormat ifmt = map_idx_fmt(type, &esz);
  DkGlesVao *vao = (ctx->cur_vao > 0 && ctx->cur_vao < DK_MAX_VAOS && g_dk.vaos[ctx->cur_vao].used)
                     ? &g_dk.vaos[ctx->cur_vao] : &ctx->default_vao;

  uint32_t max_vtx = (uint32_t)count;
  DkGpuAddr idx_addr = 0;
  uint32_t first_idx = 0;
  const uint8_t *cpu_idx = NULL;
  DkGlesBuffer *ib = NULL;

  if (vao->ibo > 0 && vao->ibo < DK_MAX_BUFFERS && g_dk.buffers[vao->ibo].used) {
    ib = &g_dk.buffers[vao->ibo];
    idx_addr = dkgles_get_buffer_gpu(ib);
    if (!idx_addr) {
      static int n_sk1;
      if (n_sk1 < 5) { n_sk1++; debugPrintf("[dkgles3] skip DE: ibo=%u sz=%u gpu_off=INVALID\n", vao->ibo, ib->size); }
      return;
    }
    first_idx = (uint32_t)((uintptr_t)indices / esz);
    if ((first_idx + (uint32_t)count) * esz <= ib->size) {
      if (ib->cpu_shadow) {
        cpu_idx = ib->cpu_shadow + first_idx * esz;
      } else if (ib->gpu_synced && ib->gpu_copy_frame == 0 &&
                 ib->gpu_off != UINT32_MAX && ib->gpu_pool < DK_MAX_DATA_POOLS &&
                 g_dk.data_pools[ib->gpu_pool].cpu_base) {
        cpu_idx = (const uint8_t *)g_dk.data_pools[ib->gpu_pool].cpu_base + ib->gpu_off + first_idx * esz;
      }
    }
  } else if (indices) {
    uint32_t bytes = (uint32_t)count * esz;
    DkStageAlloc st = dkgles_staging_alloc(bytes, 16);
    if (!st.cpu) return;
    memcpy(st.cpu, indices, bytes);
    idx_addr = st.gpu;
    first_idx = 0;
    cpu_idx = (const uint8_t *)indices;
  } else {
    static int n_sk2;
    if (n_sk2 < 5) { n_sk2++; debugPrintf("[dkgles3] skip DE: ibo=%u indices=NULL\n", vao->ibo); }
    return;
  }

  /* Scan CPU index buffer only if any enabled attribute uses client-side memory */
  if (cpu_idx && (vao->enabled_mask & ~vao->vbo_mask) != 0) {
    uint32_t mx = 0;
    for (GLsizei i = 0; i < count; i++) {
      uint32_t v = (esz == 1) ? cpu_idx[i]
                 : (esz == 2) ? ((const uint16_t *)cpu_idx)[i]
                              : ((const uint32_t *)cpu_idx)[i];
      if (v > mx) mx = v;
    }
    if (mx + 1 > max_vtx) max_vtx = mx + 1;
  }

  static uint8_t s_filt_idx[16384 * 4];
  DkGlesProgram *dp_pre = (ctx->cur_program > 0 && ctx->cur_program < DK_MAX_PROGRAMS)
                            ? &g_dk.programs[ctx->cur_program] : NULL;
  int filt_hidden = 0;
  if (cpu_idx && dp_pre) {
    filt_hidden = filter_combat_joystick_quads(ctx, dp_pre, vao, mode, count, instances,
                                               basevertex, esz, cpu_idx, s_filt_idx);
    if (filt_hidden > 0) {
      uint32_t bytes = (uint32_t)count * esz;
      DkStageAlloc st = dkgles_staging_alloc(bytes, 16);
      if (!st.cpu) return;
      memcpy(st.cpu, s_filt_idx, bytes);
      idx_addr = st.gpu;
      first_idx = 0;
    }
  }
  uint32_t gen_before = g_dk.flush_gen;
  if (!prepare_draw(max_vtx)) return;
  if (g_dk.flush_gen != gen_before) {
    if (filt_hidden > 0) {
      uint32_t bytes = (uint32_t)count * esz;
      DkStageAlloc st = dkgles_staging_alloc(bytes, 16);
      if (!st.cpu) return;
      memcpy(st.cpu, s_filt_idx, bytes);
      idx_addr = st.gpu;
      first_idx = 0;
    } else if (ib) {
      idx_addr = dkgles_get_buffer_gpu(ib);
      if (!idx_addr) return;
    } else if (indices) {
      uint32_t bytes = (uint32_t)count * esz;
      DkStageAlloc st = dkgles_staging_alloc(bytes, 16);
      if (!st.cpu) return;
      memcpy(st.cpu, indices, bytes);
      idx_addr = st.gpu;
      first_idx = 0;
    }
  }
  dkCmdBufBindIdxBuffer(g_dk.cmdbuf, ifmt, idx_addr);
  if (g_dk.draw_count < 4) {
    DkGlesProgram *dp = (ctx->cur_program > 0 && ctx->cur_program < DK_MAX_PROGRAMS) ? &g_dk.programs[ctx->cur_program] : NULL;
    debugPrintf("[dkgles3/DRAW] #%lu mode=0x%x cnt=%d fbo=%u rt=%dx%d prog=%u vs=%016llx fs=%016llx\n",
                (unsigned long)g_dk.draw_count, mode, count,
                ctx->cur_draw_fbo, g_dk.rt_w, g_dk.rt_h, ctx->cur_program,
                (unsigned long long)((dp && dp->vs) ? dp->vs->hash : 0),
                (unsigned long long)((dp && dp->fs) ? dp->fs->hash : 0));
  }
  if (instances > 1) {
    static int s_inst_log = 0;
    if (s_inst_log < 8) {
      s_inst_log++;
      debugPrintf("[dkgles3/INST] mode=0x%x cnt=%d inst=%d prog=%u fbo=%u\n",
                  mode, count, instances, ctx->cur_program, ctx->cur_draw_fbo);
    }
  }
  if (__builtin_expect(g_dk.diag_capture_active && g_dk.diag_fp != NULL, 0)) {
    diag_log_draw(ctx, mode, count, instances);
  }
  dkCmdBufDrawIndexed(g_dk.cmdbuf, map_prim(mode), (uint32_t)count, (uint32_t)instances,
                      first_idx, (int32_t)basevertex, 0);
  g_dk.draws_since_barrier = 1;
  g_dk.draw_count++;
  g_dk.perf_draws++;
  g_dk.perf_tris += (uint64_t)(count / 3) * (uint64_t)instances;
  {
    uint64_t ddt = armGetSystemTick() - dt0;
    g_dk.perf_draw_ticks += ddt;
    g_dk.spike_draw_ticks += ddt;
  }
  if (__builtin_expect(s_audit_active != 0 && count >= 1000, 0)) {
    audit_on_draw_indexed(ctx, mode, count, type, esz, first_idx, basevertex, ib, cpu_idx);
  }
}

static void do_draw_indexed(GLenum mode, GLsizei count, GLenum type, const void *indices,
                            GLsizei instances, GLint basevertex) {
  DK_LOCK();
  do_draw_indexed_locked(mode, count, type, indices, instances, basevertex);
  DK_UNLOCK();
}

void dk_glDrawElements(GLenum m, GLsizei c, GLenum t, const void *ind) { do_draw_indexed(m, c, t, ind, 1, 0); }
void dk_glDrawElementsInstanced(GLenum m, GLsizei c, GLenum t, const void *ind, GLsizei ic) { do_draw_indexed(m, c, t, ind, ic, 0); }
void dk_glDrawElementsBaseVertex(GLenum m, GLsizei c, GLenum t, const void *ind, GLint bv) { do_draw_indexed(m, c, t, ind, 1, bv); }
void dk_glDrawElementsInstancedBaseVertex(GLenum m, GLsizei c, GLenum t, const void *ind, GLsizei ic, GLint bv) { do_draw_indexed(m, c, t, ind, ic, bv); }

void dk_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
  if (count <= 0) return;
  DK_LOCK();
  uint64_t dt0 = armGetSystemTick();
  if (g_dk.frame_active && (g_dk.staging_head > DK_STAGING_SIZE - (512u * 1024u) ||
                            g_dk.gpfifo_est >= DK_MAX_GPFIFO_EST))
    dkgles_flush_midframe();
  if (prepare_draw((uint32_t)(first + count))) {
    if (__builtin_expect(g_dk.diag_capture_active && g_dk.diag_fp != NULL, 0)) {
      diag_log_draw(dkgles_cur_ctx(), mode, count, 1);
    }
    dkCmdBufDraw(g_dk.cmdbuf, map_prim(mode), (uint32_t)count, 1, (uint32_t)first, 0);
    g_dk.draws_since_barrier = 1;
    g_dk.draw_count++;
    g_dk.perf_draws++;
    g_dk.perf_tris += (uint64_t)(count / 3);
    {
      uint64_t ddt = armGetSystemTick() - dt0;
      g_dk.perf_draw_ticks += ddt;
      g_dk.spike_draw_ticks += ddt;
    }
  }
  DK_UNLOCK();
}

void dk_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei ic) {
  if (count <= 0 || ic <= 0) return;
  DK_LOCK();
  uint64_t dt0 = armGetSystemTick();
  if (g_dk.frame_active && (g_dk.staging_head > DK_STAGING_SIZE - (512u * 1024u) ||
                            g_dk.gpfifo_est >= DK_MAX_GPFIFO_EST))
    dkgles_flush_midframe();
  if (prepare_draw((uint32_t)(first + count))) {
    if (ic > 1) {
      static int s_inst_a_log = 0;
      if (s_inst_a_log < 8) {
        s_inst_a_log++;
        debugPrintf("[dkgles3/INST] mode=0x%x cnt=%d inst=%d prog=%u fbo=%u\n",
                    mode, count, ic, dkgles_cur_ctx()->cur_program, dkgles_cur_ctx()->cur_draw_fbo);
      }
    }
    if (__builtin_expect(g_dk.diag_capture_active && g_dk.diag_fp != NULL, 0)) {
      diag_log_draw(dkgles_cur_ctx(), mode, count, ic);
    }
    dkCmdBufDraw(g_dk.cmdbuf, map_prim(mode), (uint32_t)count, (uint32_t)ic, (uint32_t)first, 0);
    g_dk.draws_since_barrier = 1;
    g_dk.draw_count++;
    g_dk.perf_draws++;
    g_dk.perf_tris += (uint64_t)(count / 3) * (uint64_t)ic;
    {
      uint64_t ddt = armGetSystemTick() - dt0;
      g_dk.perf_draw_ticks += ddt;
      g_dk.spike_draw_ticks += ddt;
    }
  }
  DK_UNLOCK();
}

/* ---- Readback / Sync / Queries ----------------------------------------- */
void dk_glFinish(void) {
  if (!g_dk.initialized) return;
  DK_LOCK();
  if (g_dk.frame_active) dkgles_flush_midframe();
  dkQueueWaitIdle(g_dk.queue);
  DK_UNLOCK();
}
void dk_glFlush(void) {
  if (!g_dk.initialized) return;
  DK_LOCK();
  if (g_dk.frame_active) dkQueueFlush(g_dk.queue);
  DK_UNLOCK();
}

static float rp_f16_to_f32(uint16_t h) {
  uint32_t sign = ((uint32_t)h & 0x8000u) << 16;
  uint32_t exp = (h >> 10) & 0x1Fu;
  uint32_t mant = h & 0x03FFu;
  if (exp == 31u) return mant ? 0.0f : (sign ? -65000.0f : 65000.0f);
  if (exp == 0u) {
    if (mant == 0u) return 0.0f;
    int32_t e = 1;
    while ((mant & 0x0400u) == 0u) { mant <<= 1; e--; }
    mant &= 0x03FFu;
    uint32_t u = sign | ((uint32_t)(e + 112) << 23) | (mant << 13);
    float f; memcpy(&f, &u, 4); return f;
  }
  uint32_t u = sign | ((exp + 112u) << 23) | (mant << 13);
  float f; memcpy(&f, &u, 4); return f;
}

static uint16_t rp_f32_to_f16(float f) {
  uint32_t x; memcpy(&x, &f, 4);
  uint32_t sign = (x >> 16) & 0x8000u;
  uint32_t raw_exp = (x >> 23) & 0xFFu;
  uint32_t mant = x & 0x7FFFFFu;
  if (raw_exp == 0xFFu && mant != 0u) return 0x0000u;
  int32_t exp = (int32_t)raw_exp - 127 + 15;
  if (exp <= 0) {
    if (exp < -10) return (uint16_t)sign;
    mant = (mant | 0x800000u) >> (1 - exp);
    return (uint16_t)(sign | ((mant + 0x1000u) >> 13));
  }
  if (exp >= 31) return (uint16_t)(sign | 0x7BFFu);
  return (uint16_t)(sign | ((uint32_t)exp << 10) | ((mant + 0x1000u) >> 13));
}

static float rp_uf11_to_f32(uint32_t v) {
  uint32_t exp = (v >> 6) & 0x1Fu;
  uint32_t mant = v & 0x3Fu;
  if (exp == 31u) return mant ? 0.0f : 65024.0f;
  if (exp == 0u) {
    if (mant == 0u) return 0.0f;
    int32_t e = 1;
    while ((mant & 0x40u) == 0u) { mant <<= 1; e--; }
    mant &= 0x3Fu;
    uint32_t u = ((uint32_t)(e + 112) << 23) | (mant << 17);
    float f; memcpy(&f, &u, 4); return f;
  }
  uint32_t u = ((exp + 112u) << 23) | (mant << 17);
  float f; memcpy(&f, &u, 4); return f;
}

static float rp_uf10_to_f32(uint32_t v) {
  uint32_t exp = (v >> 5) & 0x1Fu;
  uint32_t mant = v & 0x1Fu;
  if (exp == 31u) return mant ? 0.0f : 64512.0f;
  if (exp == 0u) {
    if (mant == 0u) return 0.0f;
    int32_t e = 1;
    while ((mant & 0x20u) == 0u) { mant <<= 1; e--; }
    mant &= 0x1Fu;
    uint32_t u = ((uint32_t)(e + 112) << 23) | (mant << 18);
    float f; memcpy(&f, &u, 4); return f;
  }
  uint32_t u = ((exp + 112u) << 23) | (mant << 18);
  float f; memcpy(&f, &u, 4); return f;
}

static uint8_t rp_f32_to_u8(float f) {
  if (!(f > 0.0f)) return 0u;
  if (f >= 1.0f) return 255u;
  return (uint8_t)(f * 255.0f + 0.5f);
}

void dk_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *pixels) {
  if (w <= 0 || h <= 0) return;
  DK_LOCK();
  DkGlContext *ctx = dkgles_cur_ctx();
  uint32_t dst_comps = 4u;
  if (format == GL_RED || format == GL_ALPHA || format == GL_LUMINANCE || format == GL_DEPTH_COMPONENT) dst_comps = 1u;
  else if (format == GL_RG || format == GL_LUMINANCE_ALPHA) dst_comps = 2u;
  else if (format == GL_RGB) dst_comps = 3u;
  uint32_t dst_elem_sz = 1u;
  if (type == GL_HALF_FLOAT || type == 0x8D61u /* GL_HALF_FLOAT_OES */ ||
      type == GL_UNSIGNED_SHORT || type == GL_SHORT) dst_elem_sz = 2u;
  else if (type == GL_FLOAT || type == GL_UNSIGNED_INT || type == GL_INT) dst_elem_sz = 4u;
  uint32_t dst_bpp = dst_comps * dst_elem_sz;
  uint32_t pack_align = (ctx->pack_align > 0) ? (uint32_t)ctx->pack_align : 4u;
  uint32_t dst_row = (uint32_t)w * dst_bpp;
  uint32_t dst_pitch = (dst_row + pack_align - 1u) & ~(pack_align - 1u);
  size_t dst_bytes = (size_t)dst_pitch * (size_t)(h - 1) + (size_t)dst_row;

  uint8_t *dst_cpu = (uint8_t *)pixels;
  DkGlesBuffer *pbo = NULL;
  int ok = 1;
  if (ctx->cur_pack_buf > 0 && ctx->cur_pack_buf < DK_MAX_BUFFERS && g_dk.buffers[ctx->cur_pack_buf].used) {
    pbo = &g_dk.buffers[ctx->cur_pack_buf];
    dkgles_buf_ensure_cpu_shadow(pbo);
    size_t off = (size_t)(uintptr_t)pixels;
    if (!pbo->cpu_shadow || off + dst_bytes > pbo->size) ok = 0;
    else dst_cpu = pbo->cpu_shadow + off;
  } else if (!dst_cpu || (uintptr_t)dst_cpu < 0x10000u) {
    ok = 0;
  }
  if (ok) {
    dkgles_ensure_frame();
    int sw = 0, sh = 0;
    DkImageFormat src_fmt = DkImageFormat_RGBA8_Unorm;
    DkImageView sv_tmp;
    const DkImageView *sv = dkgles_get_read_fbo_color_view(ctx->cur_read_fbo, &sv_tmp, &sw, &sh, &src_fmt);
    uint32_t bw = 1, bh = 1, gpu_bpp = 4;
    dkgles_get_fmt_metrics(src_fmt, &bw, &bh, &gpu_bpp);
    static int s_rp_log = 0;
    if (s_rp_log < 16) {
      s_rp_log++;
      debugPrintf("[dkgles3/READPX] fbo=%u (%d,%d %dx%d) fmt=0x%x type=0x%x src_dk=%d gpu_bpp=%u dst_bpp=%u\n",
                  ctx->cur_read_fbo, x, y, w, h, format, type, (int)src_fmt, gpu_bpp, dst_bpp);
    }
    if (!sv || sw <= 0 || sh <= 0) {
      memset(dst_cpu, 0, dst_bytes);
    } else {
      int sx0 = x, sy0 = y, cw = w, ch = h;
      int dx0 = 0, dy0 = 0;
      if (sx0 < 0) { dx0 = -sx0; cw += sx0; sx0 = 0; }
      if (sy0 < 0) { dy0 = -sy0; ch += sy0; sy0 = 0; }
      if (sx0 + cw > sw) cw = sw - sx0;
      if (sy0 + ch > sh) ch = sh - sy0;
      if (dx0 > 0 || dy0 > 0 || cw < w || ch < h) {
        memset(dst_cpu, 0, dst_bytes);
      }
      if (cw > 0 && ch > 0) {
        uint32_t gpu_row = (uint32_t)cw * gpu_bpp;
        uint32_t gpu_bytes = gpu_row * (uint32_t)ch;
        DkStageAlloc st = dkgles_staging_alloc(gpu_bytes, 256);
        if (st.cpu) {
          DkImageRect sr = { (uint32_t)sx0, (uint32_t)sy0, 0, (uint32_t)cw, (uint32_t)ch, 1 };
          DkCopyBuf dst = { st.gpu, 0, 0 };
          dkgles_barrier(DkBarrier_Full, DkInvalidateFlags_L2Cache);
          dkCmdBufCopyImageToBuffer(g_dk.cmdbuf, sv, &sr, &dst, 0);
          dkgles_flush_midframe();
          const uint8_t *sp = (const uint8_t *)st.cpu;
          int exact_u8 = ((src_fmt == DkImageFormat_RGBA8_Unorm || src_fmt == DkImageFormat_RGBA8_Unorm_sRGB) &&
                          type == GL_UNSIGNED_BYTE && dst_comps == 4u);
          int exact_f16 = (src_fmt == DkImageFormat_RGBA16_Float &&
                           (type == GL_HALF_FLOAT || type == 0x8D61u) && dst_comps == 4u);
          int exact_f32 = (src_fmt == DkImageFormat_RGBA32_Float && type == GL_FLOAT && dst_comps == 4u);
          if ((exact_u8 || exact_f16 || exact_f32) && dx0 == 0 && dy0 == 0 && cw == w && ch == h && dst_pitch == gpu_row) {
            memcpy(dst_cpu, sp, gpu_bytes);
          } else {
            for (int row = 0; row < ch; row++) {
              const uint8_t *srow = sp + (size_t)row * gpu_row;
              uint8_t *drow = dst_cpu + (size_t)(dy0 + row) * dst_pitch + (size_t)dx0 * dst_bpp;
              if (exact_u8 || exact_f16 || exact_f32) {
                memcpy(drow, srow, gpu_row);
              } else if (src_fmt == DkImageFormat_RGBA16_Float && type == GL_FLOAT) {
                const uint16_t *sh_p = (const uint16_t *)srow;
                float *df = (float *)drow;
                for (int col = 0; col < cw; col++) {
                  for (uint32_t c = 0; c < dst_comps; c++)
                    df[col * dst_comps + c] = rp_f16_to_f32(sh_p[col * 4 + c]);
                }
              } else if (src_fmt == DkImageFormat_RGBA16_Float && type == GL_UNSIGNED_BYTE) {
                const uint16_t *sh_p = (const uint16_t *)srow;
                for (int col = 0; col < cw; col++) {
                  for (uint32_t c = 0; c < dst_comps; c++)
                    drow[col * dst_comps + c] = rp_f32_to_u8(rp_f16_to_f32(sh_p[col * 4 + c]));
                }
              } else if (src_fmt == DkImageFormat_RGBA32_Float && type == GL_UNSIGNED_BYTE) {
                const float *sf = (const float *)srow;
                for (int col = 0; col < cw; col++) {
                  for (uint32_t c = 0; c < dst_comps; c++)
                    drow[col * dst_comps + c] = rp_f32_to_u8(sf[col * 4 + c]);
                }
              } else if (src_fmt == DkImageFormat_RGBA32_Float &&
                         (type == GL_HALF_FLOAT || type == 0x8D61u)) {
                const float *sf = (const float *)srow;
                uint16_t *dh = (uint16_t *)drow;
                for (int col = 0; col < cw; col++) {
                  for (uint32_t c = 0; c < dst_comps; c++)
                    dh[col * dst_comps + c] = rp_f32_to_f16(sf[col * 4 + c]);
                }
              } else if (src_fmt == DkImageFormat_RG11B10_Float &&
                         (type == GL_FLOAT || type == GL_UNSIGNED_BYTE)) {
                const uint32_t *su = (const uint32_t *)srow;
                for (int col = 0; col < cw; col++) {
                  uint32_t pk = su[col];
                  float rgba[4] = {
                    rp_uf11_to_f32(pk & 0x7FFu),
                    rp_uf11_to_f32((pk >> 11) & 0x7FFu),
                    rp_uf10_to_f32((pk >> 22) & 0x3FFu),
                    1.0f
                  };
                  if (type == GL_FLOAT) {
                    float *df = (float *)drow;
                    for (uint32_t c = 0; c < dst_comps; c++)
                      df[col * dst_comps + c] = rgba[c];
                  } else {
                    for (uint32_t c = 0; c < dst_comps; c++)
                      drow[col * dst_comps + c] = rp_f32_to_u8(rgba[c]);
                  }
                }
              } else if ((src_fmt == DkImageFormat_RGBA8_Unorm || src_fmt == DkImageFormat_RGBA8_Unorm_sRGB) &&
                         type == GL_UNSIGNED_BYTE && dst_comps < 4u) {
                for (int col = 0; col < cw; col++) {
                  for (uint32_t c = 0; c < dst_comps; c++)
                    drow[col * dst_comps + c] = srow[col * 4 + c];
                }
              } else {
                uint32_t cp = (gpu_bpp < dst_bpp) ? gpu_bpp : dst_bpp;
                for (int col = 0; col < cw; col++) {
                  uint8_t *dp = drow + (size_t)col * dst_bpp;
                  memcpy(dp, srow + (size_t)col * gpu_bpp, cp);
                  if (dst_bpp > cp) memset(dp + cp, 0, dst_bpp - cp);
                }
              }
            }
          }
          if (pbo) pbo->dirty = 1;
        }
      }
    }
  }
  DK_UNLOCK();
}

GLenum dk_glGetError(void) { GLenum e = g_dk.last_error; g_dk.last_error = GL_NO_ERROR; return e; }

/* ---- Strings & Capability Queries -------------------------------------- */
static const char *const k_gl_exts[] = {
  "GL_EXT_texture_compression_dxt1",
  "GL_EXT_texture_compression_s3tc",
  "GL_EXT_texture_compression_s3tc_srgb",
  "GL_EXT_texture_compression_rgtc",
  "GL_EXT_texture_compression_bptc",
  "GL_EXT_texture_filter_anisotropic",
  "GL_OES_compressed_ETC1_RGB8_texture",
  "GL_OES_compressed_ETC2_RGB8_texture",
  "GL_OES_compressed_ETC2_RGBA8_texture",
  "GL_KHR_texture_compression_astc_ldr",
  "GL_NV_sRGB_formats",
  "GL_EXT_sRGB",
  "GL_EXT_texture_sRGB_decode",
  "GL_OES_depth24",
  "GL_OES_packed_depth_stencil",
  "GL_OES_texture_half_float",
  "GL_OES_texture_half_float_linear",
  "GL_OES_texture_float",
  "GL_OES_texture_float_linear",
  "GL_EXT_color_buffer_half_float",
  "GL_EXT_color_buffer_float",
  "GL_OES_element_index_uint",
  "GL_OES_vertex_array_object",
  "GL_EXT_map_buffer_range",
  "GL_OES_mapbuffer",
  "GL_EXT_texture_format_BGRA8888",
  "GL_EXT_texture_sRGB",
  "GL_EXT_texture_buffer",
  "GL_OES_texture_buffer",
  "GL_EXT_shader_io_blocks",
  "GL_OES_shader_io_blocks",
  "GL_OES_get_program_binary",
  "GL_EXT_copy_image",
  "GL_OES_copy_image",
  "GL_OES_EGL_image_external",
  "GL_OES_EGL_image_external_essl3",
};
static const int k_num_exts = (int)(sizeof(k_gl_exts) / sizeof(k_gl_exts[0]));

const GLubyte *dk_glGetString(GLenum name) {
  switch (name) {
    case GL_VENDOR:                   return (const GLubyte *)"Nintendo Switch (deko3d)";
    case GL_RENDERER:                 return (const GLubyte *)"Maxwell NX (dkgles3)";
    case GL_VERSION:                  return (const GLubyte *)"OpenGL ES 3.2 dkgles3 1.0";
    case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte *)"OpenGL ES GLSL ES 3.20";
    case GL_EXTENSIONS:               return (const GLubyte *)"GL_EXT_texture_compression_dxt1 GL_EXT_texture_compression_s3tc GL_EXT_texture_compression_s3tc_srgb GL_EXT_texture_compression_rgtc GL_EXT_texture_compression_bptc GL_OES_compressed_ETC1_RGB8_texture GL_OES_compressed_ETC2_RGB8_texture GL_OES_compressed_ETC2_RGBA8_texture GL_KHR_texture_compression_astc_ldr GL_NV_sRGB_formats GL_EXT_sRGB GL_EXT_texture_sRGB GL_EXT_texture_sRGB_decode GL_EXT_texture_format_BGRA8888 GL_EXT_map_buffer_range GL_OES_mapbuffer GL_OES_depth24 GL_OES_packed_depth_stencil GL_OES_texture_half_float GL_OES_texture_half_float_linear GL_OES_texture_float GL_OES_texture_float_linear GL_EXT_color_buffer_half_float GL_EXT_color_buffer_float GL_OES_vertex_array_object GL_OES_element_index_uint GL_EXT_texture_buffer GL_OES_texture_buffer GL_EXT_shader_io_blocks GL_OES_shader_io_blocks GL_OES_get_program_binary GL_EXT_copy_image GL_OES_copy_image GL_OES_EGL_image_external GL_OES_EGL_image_external_essl3";
    default:                          return (const GLubyte *)"";
  }
}

const GLubyte *dk_glGetStringi(GLenum name, GLuint index) {
  if (name == GL_EXTENSIONS && (int)index < k_num_exts) return (const GLubyte *)k_gl_exts[index];
  return (const GLubyte *)"";
}

void dk_glGetIntegerv(GLenum pname, GLint *data) {
  if (!data) return;
  switch (pname) {
    case GL_MAJOR_VERSION:                 *data = 3; break;
    case GL_MINOR_VERSION:                 *data = 2; break;
    case 0x8C2B /* GL_MAX_TEXTURE_BUFFER_SIZE */: *data = 65536; break;
    case 0x919F /* GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT */: *data = 256; break;
    case 0x82DA /* GL_MAX_VERTEX_ATTRIB_BINDINGS */: *data = 16; break;
    case 0x82D9 /* GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET */: *data = 2047; break;
    case 0x826E /* GL_MAX_UNIFORM_LOCATIONS */: *data = 1024; break;
    case 0x82E8 /* GL_MAX_LABEL_LENGTH */: *data = 256; break;
    case GL_NUM_EXTENSIONS:                *data = k_num_exts; break;
    case GL_MAX_TEXTURE_SIZE:
    case GL_MAX_RENDERBUFFER_SIZE:         *data = 4096; break;
    case GL_MAX_CUBE_MAP_TEXTURE_SIZE:     *data = 2048; break;
    case GL_MAX_3D_TEXTURE_SIZE:           *data = 256; break;
    case GL_MAX_ARRAY_TEXTURE_LAYERS:      *data = 256; break;
    case GL_MAX_VERTEX_ATTRIBS:            *data = DK_MAX_ATTRIBS; break;
    case GL_MAX_VERTEX_UNIFORM_VECTORS:    *data = 256; break;
    case GL_MAX_FRAGMENT_UNIFORM_VECTORS:  *data = 256; break;
    case GL_MAX_VARYING_VECTORS:           *data = 16; break;
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: *data = 32; break;
    case GL_MAX_TEXTURE_IMAGE_UNITS:       *data = DK_MAX_TEX_UNITS; break;
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS:*data = DK_MAX_TEX_UNITS; break;
    case GL_MAX_COLOR_ATTACHMENTS:
    case GL_MAX_DRAW_BUFFERS:              *data = DK_MAX_MRT; break;
    case GL_MAX_SAMPLES:
    case GL_MAX_COLOR_TEXTURE_SAMPLES:
    case GL_MAX_DEPTH_TEXTURE_SAMPLES:
    case GL_MAX_INTEGER_SAMPLES:
    case GL_SAMPLE_BUFFERS:
    case GL_SAMPLES:                       *data = 0; break;
    case GL_MAX_UNIFORM_BUFFER_BINDINGS:   *data = 16; break;
    case GL_MAX_UNIFORM_BLOCK_SIZE:        *data = 65536; break;
    case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT:*data = 256; break;
    case 0x8A2B /* GL_MAX_VERTEX_UNIFORM_BLOCKS */:               *data = 12; break;
    case 0x8A2D /* GL_MAX_FRAGMENT_UNIFORM_BLOCKS */:             *data = 12; break;
    case 0x8A2E /* GL_MAX_COMBINED_UNIFORM_BLOCKS */:             *data = 24; break;
    case 0x8B4A /* GL_MAX_VERTEX_UNIFORM_COMPONENTS */:           *data = 1024; break;
    case 0x8B49 /* GL_MAX_FRAGMENT_UNIFORM_COMPONENTS */:         *data = 1024; break;
    case 0x8A31 /* GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS */:  *data = 50000; break;
    case 0x8A33 /* GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS */:*data = 50000; break;
    case 0x90DD /* GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS */:        *data = 16; break;
    case 0x90DC /* GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS */:        *data = 16; break;
    case 0x90DB /* GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS */:         *data = 16; break;
    case 0x90D6 /* GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS */:          *data = 16; break;
    case 0x90D7 /* GL_MAX_GEOMETRY_SHADER_STORAGE_BLOCKS */:        *data = 16; break;
    case 0x90D8 /* GL_MAX_TESS_CONTROL_SHADER_STORAGE_BLOCKS */:    *data = 16; break;
    case 0x90D9 /* GL_MAX_TESS_EVALUATION_SHADER_STORAGE_BLOCKS */: *data = 16; break;
    case 0x90DA /* GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS */:        *data = 16; break;
    case 0x90DE /* GL_MAX_SHADER_STORAGE_BLOCK_SIZE */:             *data = 16777216; break;
    case 0x8F38 /* GL_MAX_IMAGE_UNITS */:                           *data = 8; break;
    case 0x92DC /* GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS */:        *data = 0; break;
    case 0x90EB /* GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS */:        *data = 1024; break;
    case 0x8262 /* GL_MAX_COMPUTE_SHARED_MEMORY_SIZE */:            *data = 32768; break;
    case 0x90CF /* GL_MAX_FRAGMENT_IMAGE_UNIFORMS */:               *data = 8; break;
    case 0x8F39 /* GL_MAX_COMBINED_IMAGE_UNIFORMS */:               *data = 8; break;
    case 0x90D1 /* GL_MAX_COMPUTE_IMAGE_UNIFORMS */:                *data = 8; break;
    case GL_NUM_PROGRAM_BINARY_FORMATS:    *data = 1; break;
    case GL_PROGRAM_BINARY_FORMATS:        *data = (GLint)0x444B5042u; break;
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS:*data = 12; break;
    case GL_COMPRESSED_TEXTURE_FORMATS:
      data[0]  = GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
      data[1]  = GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
      data[2]  = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
      data[3]  = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
      data[4]  = GL_COMPRESSED_SRGB_S3TC_DXT1_EXT;
      data[5]  = GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT;
      data[6]  = GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT;
      data[7]  = GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT;
      data[8]  = GL_COMPRESSED_RGB8_ETC2;
      data[9]  = GL_COMPRESSED_RGBA8_ETC2_EAC;
      data[10] = GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
      data[11] = GL_COMPRESSED_RGBA_ASTC_6x6_KHR;
      break;
    case GL_MAX_VIEWPORT_DIMS:             data[0] = 4096; data[1] = 4096; break;
    case GL_VIEWPORT:                      data[0] = g_dk.vp_x; data[1] = g_dk.vp_y; data[2] = g_dk.vp_w; data[3] = g_dk.vp_h; break;
    case GL_SCISSOR_BOX:                   data[0] = g_dk.sc_x; data[1] = g_dk.sc_y; data[2] = g_dk.sc_w; data[3] = g_dk.sc_h; break;
    case GL_FRAMEBUFFER_BINDING:           *data = (GLint)dkgles_cur_ctx()->cur_draw_fbo; break;
    case GL_READ_FRAMEBUFFER_BINDING:      *data = (GLint)dkgles_cur_ctx()->cur_read_fbo; break;
    case GL_RENDERBUFFER_BINDING:          *data = (GLint)dkgles_cur_ctx()->cur_rbo; break;
    case GL_CURRENT_PROGRAM:               *data = (GLint)dkgles_cur_ctx()->cur_program; break;
    case GL_ACTIVE_TEXTURE:                *data = (GLint)(GL_TEXTURE0 + dkgles_cur_ctx()->active_tex_unit); break;
    case GL_TEXTURE_BINDING_2D:            *data = (GLint)dkgles_cur_ctx()->bound_tex_2d[dkgles_cur_ctx()->active_tex_unit]; break;
    case 0x88ED /* GL_PIXEL_PACK_BUFFER_BINDING */:   *data = (GLint)dkgles_cur_ctx()->cur_pack_buf; break;
    case 0x88EF /* GL_PIXEL_UNPACK_BUFFER_BINDING */: *data = (GLint)dkgles_cur_ctx()->cur_unpack_buf; break;
    case 0x8F36 /* GL_COPY_READ_BUFFER_BINDING */:    *data = (GLint)dkgles_cur_ctx()->cur_copy_read_buf; break;
    case 0x8F37 /* GL_COPY_WRITE_BUFFER_BINDING */:   *data = (GLint)dkgles_cur_ctx()->cur_copy_write_buf; break;
    case GL_RED_BITS:
    case GL_GREEN_BITS:
    case GL_BLUE_BITS:
    case GL_ALPHA_BITS:
    case GL_STENCIL_BITS:                  *data = 8; break;
    case GL_DEPTH_BITS:                    *data = 24; break;
    case GL_SUBPIXEL_BITS:                 *data = 8; break;
    default:                               *data = 0; break;
  }
}

void dk_glGetIntegeri_v(GLenum target, GLuint index, GLint *data) {
  if (!data) return;
  switch (target) {
    case 0x91BF /* GL_MAX_COMPUTE_WORK_GROUP_SIZE */:
      *data = (index == 2) ? 64 : 1024;
      break;
    case 0x91BE /* GL_MAX_COMPUTE_WORK_GROUP_COUNT */:
      *data = 65535;
      break;
    default:
      *data = 0;
      break;
  }
}

void dk_glGetInternalformativ(GLenum target, GLenum internalformat, GLenum pname, GLsizei bufSize, GLint *params) {
  (void)target; (void)internalformat;
  if (!params || bufSize <= 0) return;
  if (pname == GL_SAMPLES || pname == GL_NUM_SAMPLE_COUNTS) *params = 0;
  else *params = 0;
}

void dk_glGetBooleanv(GLenum pname, GLboolean *data) {
  if (!data) return;
  if (pname == GL_COLOR_WRITEMASK) { memcpy(data, g_dk.color_mask[0], 4); return; }
  GLint v = 0; dk_glGetIntegerv(pname, &v); *data = v ? GL_TRUE : GL_FALSE;
}

void dk_glGetFloatv(GLenum pname, GLfloat *data) {
  if (!data) return;
  if (pname == GL_COLOR_CLEAR_VALUE) { memcpy(data, g_dk.clear_color, 16); return; }
  if (pname == GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT) { *data = 16.0f; return; }
  *data = 0.0f;
}
