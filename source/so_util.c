/* so_util.c -- Dual-path Horizon OS ARM64 ELF64 loader (svcMapProcessCodeMemory
 * on Atmosphère Switch, svcCreateCodeMemory fallback on Ryujinx).
 * Parses PT_DYNAMIC directly (handles stripped libUE4.so), skips apkguard's
 * 255 MB VA gap LOAD[4], decrypts [0x02079580 .. 0x02c4c9be) in-place, and
 * patches the 3 remaining raw Linux `svc #0` wrappers.
 * Kernel mapping pattern adapted from BanhMi93P/megabonk-nx/source/so_util.c. */
#include "so_util.h"
#include "bh3_svc.h"
#include "error.h"
#include "hf_crash_handler.h"
#include "hf_log.h"
#include "hf_root.h"

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef DT_RELR
#define DT_RELR    36
#define DT_RELRSZ  35
#endif
#define DT_ANDROID_RELR   0x6fffe000
#define DT_ANDROID_RELRSZ 0x6fffe001

#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((a) - 1))

/* Known apkguard / Linux svc #0 offsets inside Hyper Front V3.13 Hotfix 4 libUE4.so */
#define UE4_APKGUARD_INIT_STUB 0x1a961010u
#define UE4_ORIG_FIRST_CTOR    0x03d8f28cu
#define UE4_SVC_OPENAT_VA      0x08977864u
#define UE4_SVC_PREAD64_VA     0x08977918u
#define UE4_SVC_CLOSE_VA       0x08977998u

static HfSoModule *g_so_list = NULL;

static inline Handle hf_proc_handle(void) {
  Handle h = envGetOwnProcessHandle();
  return (h != INVALID_HANDLE) ? h : CUR_PROCESS_HANDLE;
}

#if 0
static int is_libue4(const char *name) {
  return name && strstr(name, "libUE4") != NULL;
}
#endif

/* Overrides weak stub in hf_crash_handler.c */
int crash_resolve_module(uintptr_t addr, char *name_out, size_t name_cap,
                         uintptr_t *base_out) {
  for (HfSoModule *m = g_so_list; m; m = m->next) {
    uintptr_t b = m->finalized ? m->load_virtbase : m->load_base;
    if (addr >= b && addr < b + m->load_size) {
      snprintf(name_out, name_cap, "%s", m->name);
      if (base_out) *base_out = b;
      return 1;
    }
  }
  return 0;
}

void hf_apkguard_decrypt_rodata(uint8_t *base, uint32_t offset, uint32_t size) {
  uint8_t *p = base + offset;
  for (uint32_t i = 0; i < size; i++) {
    uint8_t b = p[i];
    uint8_t r = (uint8_t)((b >> 5) | (b << 3));
    p[i] = (uint8_t)(r ^ 0x37u);
  }
}

#if 0
static void patch_ue4_svc_sites(HfSoModule *mod) {
  static const struct { uintptr_t va; const char *label; } kSvcs[] = {
      { UE4_SVC_OPENAT_VA,  "openat"  },
      { UE4_SVC_PREAD64_VA, "pread64" },
      { UE4_SVC_CLOSE_VA,   "close"   },
  };
  for (size_t i = 0; i < sizeof(kSvcs) / sizeof(kSvcs[0]); i++) {
    uintptr_t va = kSvcs[i].va;
    if (va + 4 <= mod->load_size) {
      uint32_t *ins = (uint32_t *)(mod->load_base + va);
      if (*ins == 0xD4000001u) {
        /* movn x0, #37 -> x0 = -38 (-ENOSYS), prevents Horizon OS SVC panic */
        *ins = 0x928004A0u;
        hf_log_printf("[so] Patched svc #0 (%s) @ %s+0x%lx -> -ENOSYS\n",
                      kSvcs[i].label, mod->name, (unsigned long)va);
      } else {
        hf_log_printf("[so/WARN] Expected svc #0 @ +0x%lx, found 0x%08x\n",
                      (unsigned long)va, *ins);
      }
    }
  }
}

static void patch_ue4_media_select_player(HfSoModule *mod) {
  const uintptr_t va = 0x79195ecul;
  if (va + 4 <= mod->load_size) {
    uint32_t *ins = (uint32_t *)(mod->load_base + va);
    if (*ins == 0x37f80128u) {
      /* FMediaPlayerFacade::SelectPlayer checks r.ForceDesiredMediaPlayer >= 0
       * and redirects to ElectraPlayer (not compiled into libUE4.so).
       * Rewrite tbnz w8, #31, 0x7919610 -> b 0x7919610 so DesiredPlayerName
       * (AndroidMedia) is always respected. */
      *ins = 0x14000009u;
      armDCacheFlush(ins, 4);
      armICacheInvalidate(ins, 4);
      hf_log_printf("[ue4] Patched SelectPlayer ElectraPlayer override @ 0x%lx\n",
                    (unsigned long)va);
    } else {
      hf_log_printf("[ue4/WARN] Expected 0x37f80128 @ SelectPlayer+0x%lx, found 0x%08x\n",
                    (unsigned long)va, *ins);
    }
  }
}

static inline uint32_t encode_arm64_b(uintptr_t pc, uintptr_t target) {
  int64_t diff = (int64_t)target - (int64_t)pc;
  return 0x14000000u | ((uint32_t)(diff >> 2) & 0x03FFFFFFu);
}

/* Guards 6 unguarded TArray<AActor*> element loads in the Minimap Region Manager
 * (0x5959938, 0x595987c, 0x5959c58, 0x59bdf28). When *_Global sublevel is unloaded
 * and reloaded during nav recovery, UE4 GC nulls deleted region-volume entries
 * without shrinking the arrays, causing a NULL+0x148 read crash on GameThread.
 * Trampolines live in verified-zero RX tail padding of PT_LOAD[2] [0x96ceaf0, 0x96cf000). */
static void patch_ue4_minimap_region_null_guards(HfSoModule *mod) {
  static const struct {
    uintptr_t patch_va;
    uint32_t  orig_insn;
    uint32_t  reg;
    uintptr_t skip_va;
    uintptr_t resume_va;
    uintptr_t cave_va;
    const char *label;
  } kGuards[] = {
      { 0x59599d8u, 0xf8408736u, 22u, 0x5959a74u, 0x59599dcu, 0x96ceb00u, "FindContainingZone"  },
      { 0x59598d8u, 0xf940010au, 10u, 0x59598e4u, 0x59598dcu, 0x96ceb10u, "FindZoneActor0"      },
      { 0x59598f0u, 0xf940010au, 10u, 0x59598e4u, 0x59598f4u, 0x96ceb20u, "FindZoneActorN"      },
      { 0x5959c90u, 0xf94002d5u, 21u, 0x5959ca0u, 0x5959c94u, 0x96ceb30u, "FindZoneXY0"         },
      { 0x5959cacu, 0xf94002d5u, 21u, 0x5959ca0u, 0x5959cb0u, 0x96ceb40u, "FindZoneXYN"         },
      { 0x59be034u, 0xf940012bu, 11u, 0x59be028u, 0x59be038u, 0x96ceb50u, "UpdateMinimapRegion" },
  };
  int patched = 0;
  for (size_t i = 0; i < sizeof(kGuards) / sizeof(kGuards[0]); i++) {
    uintptr_t pva = kGuards[i].patch_va;
    uintptr_t cva = kGuards[i].cave_va;
    if (pva + 4u > mod->load_size || cva + 16u > mod->load_size) {
      hf_log_printf("[ue4/WARN] MinimapRegion guard %s out of bounds\n", kGuards[i].label);
      continue;
    }
    uint32_t *ins  = (uint32_t *)(mod->load_base + pva);
    uint32_t *cave = (uint32_t *)(mod->load_base + cva);
    if (*ins != kGuards[i].orig_insn) {
      hf_log_printf("[ue4/WARN] MinimapRegion guard %s @ +0x%lx: expected 0x%08x, found 0x%08x\n",
                    kGuards[i].label, (unsigned long)pva, kGuards[i].orig_insn, *ins);
      continue;
    }
    if (cave[0] != 0u || cave[1] != 0u || cave[2] != 0u || cave[3] != 0u) {
      hf_log_printf("[ue4/WARN] MinimapRegion guard %s cave @ +0x%lx not zeroed\n",
                    kGuards[i].label, (unsigned long)cva);
      continue;
    }
    cave[0] = kGuards[i].orig_insn;
    cave[1] = 0xB5000040u | (kGuards[i].reg & 31u); /* cbnz X<reg>, +8 (preserves NZCV) */
    cave[2] = encode_arm64_b(cva + 8u,  kGuards[i].skip_va);
    cave[3] = encode_arm64_b(cva + 12u, kGuards[i].resume_va);
    *ins    = encode_arm64_b(pva, cva);
    armDCacheFlush(cave, 16);
    armICacheInvalidate(cave, 16);
    armDCacheFlush(ins, 4);
    armICacheInvalidate(ins, 4);
    patched++;
  }
  hf_log_printf("[ue4] Patched %d/6 MinimapRegion NULL-element guards (cave=0x96ceb00)\n", patched);
}

/* Disable UE4 BinnedAllocFromOS 4 MB (0x400000) slab floor and +64 KB alignment
 * slack (+0x5e1d9ac, +0x5e1d9b8). On Switch (no kernel partial munmap), carving
 * 64x64 KB pools from one 4 MB memalign() traps ~2.3 GB of zombie RAM whenever
 * even 1 pool survives. Because hf_mmap() always returns 64 KB-aligned pointers
 * for anonymous mappings, allocating exact AlignUp(Size, 4 KB) lets every
 * BinnedFreeToOS(p, 64 KB) immediately free() its physical Switch RAM. */
static void patch_ue4_binned_alloc_no_4mb_slab(HfSoModule *mod) {
  const uintptr_t va_slack = 0x5e1d9acu;
  const uintptr_t va_csel  = 0x5e1d9b8u;
  if (va_csel + 4u > mod->load_size) {
    hf_log_printf("[ue4/WARN] BinnedAllocFromOS patch out of bounds\n");
    return;
  }
  uint32_t *p_slack = (uint32_t *)(mod->load_base + va_slack);
  uint32_t *p_csel  = (uint32_t *)(mod->load_base + va_csel);
  if (*p_slack != 0x8b090108u || *p_csel != 0x9a898115u) {
    hf_log_printf("[ue4/WARN] BinnedAllocFromOS mismatch: +0x%lx=0x%08x +0x%lx=0x%08x\n",
                  (unsigned long)va_slack, *p_slack, (unsigned long)va_csel, *p_csel);
    return;
  }
  *p_slack = 0xd503201fu; /* nop */
  *p_csel  = 0xaa0803f5u; /* mov x21, x8 */
  armDCacheFlush(p_slack, 16);
  armICacheInvalidate(p_slack, 16);
  hf_log_printf("[ue4] Patched BinnedAllocFromOS (disabled 4MB zombie slab @ +0x5e1d9ac/+0x5e1d9b8)\n");
}

/* Disable UBFPlayerCtrlCompFPSMonito automatic graphics downgrade & dialog
 * ("Cấu hình hiện tại quá nặng. Game đã tự điều chỉnh chất lượng hình ảnh.").
 *   +0x496b5dc CheckSettingValid(): str x21, [sp, #-48]! / stp x20, x19, [sp, #16]
 *     -> mov w0, #-1 (0x12800000) ; ret (0xd65f03c0)
 *     OnFlowStateChanged (+0x496b184: tbnz w0, #31) immediately skips AutoSwitch & dialog.
 *   +0x496b534 RecordFPS(): stp x20, x19, [sp, #-32]!
 *     -> ret (0xd65f03c0) (skips unused per-tick FPS sample TArray appends). */
static void patch_ue4_disable_auto_quality_downgrade(HfSoModule *mod) {
  const uintptr_t va_check = 0x496b5dcul;
  const uintptr_t va_rec   = 0x496b534ul;
  int ok = 0;
  if (va_check + 8 <= mod->load_size) {
    uint32_t *ins = (uint32_t *)(mod->load_base + va_check);
    if (ins[0] == 0xf81d0ff5u && ins[1] == 0xa9014ff4u) {
      ins[0] = 0x12800000u; /* mov w0, #-1 */
      ins[1] = 0xd65f03c0u; /* ret */
      armDCacheFlush(ins, 8);
      armICacheInvalidate(ins, 8);
      ok++;
    } else {
      hf_log_printf("[ue4/WARN] AutoQuality CheckSettingValid mismatch @ +0x%lx: 0x%08x 0x%08x\n",
                    (unsigned long)va_check, ins[0], ins[1]);
    }
  }
  if (va_rec + 4 <= mod->load_size) {
    uint32_t *ins = (uint32_t *)(mod->load_base + va_rec);
    if (ins[0] == 0xa9be4ff4u) {
      ins[0] = 0xd65f03c0u; /* ret */
      armDCacheFlush(ins, 4);
      armICacheInvalidate(ins, 4);
      ok++;
    } else {
      hf_log_printf("[ue4/WARN] AutoQuality RecordFPS mismatch @ +0x%lx: 0x%08x\n",
                    (unsigned long)va_rec, ins[0]);
    }
  }
  if (ok == 2) {
    hf_log_printf("[ue4] Patched UBFPlayerCtrlCompFPSMonito auto-quality downgrade (CheckSettingValid->-1, RecordFPS->ret)\n");
  }
}
#endif

static void bh3_xor_range_0x70(uint8_t *p, size_t n) {
  size_t i = 0;
  while (i < n && (((uintptr_t)(p + i)) & 7u)) {
    p[i++] ^= 0x70u;
  }
  uint64_t key64 = 0x7070707070707070ULL;
  while (i + 8 <= n) {
    *(uint64_t *)(p + i) ^= key64;
    i += 8;
  }
  while (i < n) {
    p[i++] ^= 0x70u;
  }
}

static void bh3_xor_section_0x70(uint8_t *buf, uintptr_t va, size_t sz) {
  size_t align_off = ((va + 0xFFFu) & ~0xFFFu) - va;
  if (align_off > sz) align_off = sz;
  if (align_off > 0) bh3_xor_range_0x70(buf, align_off);
  size_t p = align_off;
  while (p + 0x2000u <= sz) {
    bh3_xor_range_0x70(buf + p, 0x1000u);
    p += 0x2000u;
  }
  if (p < sz) bh3_xor_range_0x70(buf + p, sz - p);
}

static void patch_cntvct_to_cntpct(HfSoModule *mod) {
  int patched = 0;
  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || !(p->p_flags & PF_X) || p->p_filesz < 4) continue;
    uintptr_t start = (uintptr_t)p->p_vaddr;
    uintptr_t end   = start + (uintptr_t)p->p_filesz;
    if (end > mod->load_size) end = mod->load_size;
    uint32_t *ins = (uint32_t *)(mod->load_base + start);
    size_t count = (end - start) / 4;
    for (size_t j = 0; j < count; j++) {
      if ((ins[j] & 0xFFFFFFE0u) == 0xD53BE040u) {
        /* Horizon OS disables EL0VCTEN (cntvct_el0 traps ESR=0x6234f801);
         * rewrite to cntpct_el0 (EL0PCTEN=1, same 19.2 MHz counter). */
        ins[j] = 0xD53BE020u | (ins[j] & 0x1Fu);
        patched++;
        if (patched <= 8) {
          hf_log_printf("[so] Patched mrs cntvct_el0 -> cntpct_el0 @ %s+0x%lx\n",
                        mod->name, (unsigned long)(start + j * 4));
        }
      } else if ((ins[j] & 0xFFFFFC00u) == 0xD5380400u) {
        /* EL1 ID_AA64{PFR,ZFR,DFR,ISAR,MMFR}*_EL1 traps in Horizon OS EL0 (and Ryujinx).
         * Return 0 (no ARMv8.1+/SVE/PAUTH/BTI extensions on Cortex-A57). */
        uint32_t orig = ins[j];
        ins[j] = 0xD2800000u | (orig & 0x1Fu); /* mov x<rt>, #0 */
        patched++;
        if (patched <= 12) {
          hf_log_printf("[so] Patched mrs ID_AA64*(0x%08x) -> mov x%u, #0 @ %s+0x%lx\n",
                        orig, (unsigned)(orig & 0x1Fu), mod->name, (unsigned long)(start + j * 4));
        }
      }
    }
  }
  if (patched > 0)
    hf_log_printf("[so] Total MRS sysreg patches in %s: %d\n", mod->name, patched);
}

/* Note: Bionic TLS (hf_install_bionic_tls) installs a valid zeroed 4 KB TLS
 * block into tpidr_el0 (with [tpidr_el0 + 0x28] == 0) on the main thread and
 * every pthread_create worker thread, so stack-canary checks pass natively
 * without binary instruction patching. (The old lookahead patcher had false
 * positives that NOPped real b.ne branches, e.g. TJsonReader at +0x3db3c78.) */

static void process_relr(HfSoModule *mod, const Elf64_Xword *relr, size_t relrsz) {
  uintptr_t where = 0;
  size_t count = relrsz / sizeof(Elf64_Xword);
  for (size_t i = 0; i < count; i++) {
    Elf64_Xword entry = relr[i];
    if ((entry & 1) == 0) {
      where = (uintptr_t)entry;
      if (where + 8 <= mod->load_size)
        *(uint64_t *)(mod->load_base + where) += (uint64_t)mod->load_virtbase;
      where += 8;
    } else {
      for (int bit = 1; bit < 64; bit++) {
        if (entry & (1ull << bit)) {
          uintptr_t slot = where + (uintptr_t)(bit - 1) * 8;
          if (slot + 8 <= mod->load_size)
            *(uint64_t *)(mod->load_base + slot) += (uint64_t)mod->load_virtbase;
        }
      }
      where += 63 * 8;
    }
  }
}

/* Estimate dynsym count safely using DT_GNU_HASH / DT_HASH / strtab gap */
static size_t estimate_num_syms(const HfSoModule *mod) {
  if (mod->strtab_va > mod->symtab_va) {
    return (mod->strtab_va - mod->symtab_va) / sizeof(Elf64_Sym);
  }
  return 0;
}

static void *resolve_sym_global(const char *name) {
  if (!name || !name[0])
    return NULL;
  void *imp = hf_import_resolve(name);
  if (imp)
    return imp;
  return hf_so_resolve_external(name);
}

static uintptr_t lookup_export_in_mod(const HfSoModule *mod, const char *name) {
  if (!mod || !name || !mod->symtab_va || !mod->strtab_va || !mod->num_syms)
    return 0;
  uintptr_t base = mod->finalized ? mod->load_virtbase : mod->load_base;
  const Elf64_Sym *syms = (const Elf64_Sym *)(base + mod->symtab_va);
  const char *strtab = (const char *)(base + mod->strtab_va);
  for (size_t i = 1; i < mod->num_syms; i++) {
    if (syms[i].st_shndx == SHN_UNDEF) continue;
    if (ELF64_ST_BIND(syms[i].st_info) == STB_LOCAL) continue;
    if (syms[i].st_name >= mod->strsz) continue;
    const char *sname = strtab + syms[i].st_name;
    if (sname[0] == name[0] && strcmp(sname, name) == 0)
      return mod->load_virtbase + syms[i].st_value;
  }
  return 0;
}

void *hf_so_symbol(const HfSoModule *mod, const char *sym_name) {
  return (void *)lookup_export_in_mod(mod, sym_name);
}

void *hf_so_resolve_external(const char *sym_name) {
  if (!sym_name) return NULL;
  for (HfSoModule *m = g_so_list; m; m = m->next) {
    uintptr_t a = lookup_export_in_mod(m, sym_name);
    if (a) return (void *)a;
  }
  return NULL;
}

HfSoModule *hf_so_find_by_addr(const void *addr) {
  uintptr_t a = (uintptr_t)addr;
  for (HfSoModule *m = g_so_list; m; m = m->next) {
    uintptr_t b = m->finalized ? m->load_virtbase : m->load_base;
    if (a >= b && a < b + m->load_size)
      return m;
  }
  return NULL;
}

static void so_finalize_mapping(HfSoModule *mod) {
  const size_t num_pages = mod->load_size / 0x1000;
  uint8_t *is_x_page = (uint8_t *)calloc(num_pages, 1);
  if (!is_x_page) fatal_error("OOM in so_finalize_mapping(%s)", mod->name);

  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || !(p->p_flags & PF_X))
      continue;
    size_t first = p->p_vaddr / 0x1000;
    size_t last = (ALIGN_UP(p->p_vaddr + p->p_memsz, 0x1000) / 0x1000);
    for (size_t pg = first; pg < last && pg < num_pages; pg++)
      is_x_page[pg] = 1;
  }

  if (mod->svc_cave_va && mod->svc_cave_va / 0x1000 < num_pages) {
    is_x_page[mod->svc_cave_va / 0x1000] = 1;
  }

  armDCacheFlush((void *)mod->load_base, mod->load_size);

  if (envGetOwnProcessHandle() == INVALID_HANDLE) {
    /* Ryujinx / no-KProcess-handle fallback: CodeMemory SVCs */
    mod->used_codemem = 1;
    mod->num_cm_runs = 0;
    size_t pg = 0;
    while (pg < num_pages) {
      int want_x = is_x_page[pg];
      size_t run_end = pg;
      while (run_end < num_pages && is_x_page[run_end] == want_x)
        run_end++;
      if (mod->num_cm_runs >= HF_MAX_CM_RUNS) {
        free(is_x_page);
        fatal_error("Too many CodeMemory runs in %s", mod->name);
      }
      void *src = (uint8_t *)mod->load_base + pg * 0x1000;
      void *dst = (uint8_t *)mod->load_virtbase + pg * 0x1000;
      u64 sz = (u64)(run_end - pg) * 0x1000;
      void *saved = malloc((size_t)sz);
      if (saved) memcpy(saved, src, (size_t)sz);

      Handle h = INVALID_HANDLE;
      Result rc = svcCreateCodeMemory(&h, src, sz);
      if (R_FAILED(rc)) {
        free(saved); free(is_x_page);
        fatal_error("svcCreateCodeMemory failed (%s): 0x%08x", mod->name, rc);
      }
      if (want_x) {
        if (saved) {
          virtmemLock();
          void *rw_alias = virtmemFindAslr((size_t)sz, 0x1000);
          VirtmemReservation *rrv = rw_alias ? virtmemAddReservation(rw_alias, (size_t)sz) : NULL;
          virtmemUnlock();
          if (rw_alias && R_SUCCEEDED(svcControlCodeMemory(h, CodeMapOperation_MapOwner, rw_alias, sz, Perm_Rw))) {
            memcpy(rw_alias, saved, (size_t)sz);
            armDCacheFlush(rw_alias, (size_t)sz);
            svcControlCodeMemory(h, CodeMapOperation_UnmapOwner, rw_alias, sz, 0);
          }
          virtmemLock(); if (rrv) virtmemRemoveReservation(rrv); virtmemUnlock();
        }
        rc = svcControlCodeMemory(h, CodeMapOperation_MapSlave, dst, sz, Perm_Rx);
      } else {
        rc = svcControlCodeMemory(h, CodeMapOperation_MapOwner, dst, sz, Perm_Rw);
        if (R_SUCCEEDED(rc) && saved) {
          memcpy(dst, saved, (size_t)sz);
          armDCacheFlush(dst, (size_t)sz);
        }
      }
      free(saved);
      if (R_FAILED(rc)) {
        svcCloseHandle(h);
        free(is_x_page);
        fatal_error("svcControlCodeMemory failed (%s x=%d): 0x%08x", mod->name, want_x, rc);
      }
      mod->cm_runs[mod->num_cm_runs].handle = (uint32_t)h;
      mod->cm_runs[mod->num_cm_runs].vaddr  = (uintptr_t)dst;
      mod->cm_runs[mod->num_cm_runs].size   = (size_t)sz;
      mod->cm_runs[mod->num_cm_runs].is_rx  = want_x;
      mod->num_cm_runs++;
      pg = run_end;
    }
    hf_log_printf("[so] %s mapped RX/RW via CodeMemory (%d runs, Ryujinx path)\n",
                  mod->name, mod->num_cm_runs);
  } else {
    /* Real Atmosphère Switch path */
    Handle proc = envGetOwnProcessHandle();
    Result rc = svcMapProcessCodeMemory(proc, (u64)mod->load_virtbase, (u64)mod->load_base, mod->load_size);
    if (R_FAILED(rc)) {
      free(is_x_page);
      fatal_error("svcMapProcessCodeMemory failed (%s): 0x%08x", mod->name, rc);
    }
    for (int want_x = 1; want_x >= 0; want_x--) {
      size_t pg = 0;
      while (pg < num_pages) {
        if (is_x_page[pg] != want_x) { pg++; continue; }
        size_t run_end = pg;
        while (run_end < num_pages && is_x_page[run_end] == want_x)
          run_end++;
        u64 addr = (u64)mod->load_virtbase + pg * 0x1000;
        u64 sz   = (u64)(run_end - pg) * 0x1000;
        rc = svcSetProcessMemoryPermission(proc, addr, sz, want_x ? Perm_Rx : Perm_Rw);
        if (R_FAILED(rc)) {
          free(is_x_page);
          fatal_error("svcSetProcessMemoryPermission(%s %s 0x%llx) failed: 0x%08x",
                      mod->name, want_x ? "RX" : "RW", (unsigned long long)sz, rc);
        }
        pg = run_end;
      }
    }
    hf_log_printf("[so] %s mapped RX/RW via ProcessCodeMemory (Switch HW path)\n", mod->name);
  }

  free(is_x_page);
  armICacheInvalidate((void *)mod->load_virtbase, mod->load_size);
  mod->finalized = 1;
}

static void hf_so_commit_rwx_to_rx(uintptr_t caller_pc);

static void bh3_unity_quit_hook(void) {
  static volatile int s_qcnt = 0;
  int n = __sync_fetch_and_add(&s_qcnt, 1);
  if (n < 16) {
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    HfSoModule *m = hf_so_find_by_addr((void *)lr);
    hf_log_printf("[unity/QUIT] BLOCKED Quit #%d! lr=0x%lx (%s+0x%lx)\n",
                  n, (unsigned long)lr,
                  m ? m->name : "nro",
                  (unsigned long)(m ? (lr - m->load_virtbase) : lr));
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    for (int d = 0; d < 8 && fp && ((uintptr_t)fp & 7) == 0 && (uintptr_t)fp > 0x100000u; d++) {
      uintptr_t next_fp = fp[0];
      uintptr_t ret_pc  = fp[1];
      if (!ret_pc) break;
      HfSoModule *fm = hf_so_find_by_addr((void *)ret_pc);
      hf_log_printf("[unity/QUIT]   bt[%d] 0x%lx (%s+0x%lx)\n",
                    d, (unsigned long)ret_pc,
                    fm ? fm->name : "nro",
                    (unsigned long)(fm ? (ret_pc - fm->load_virtbase) : ret_pc));
      if (next_fp <= (uintptr_t)fp || next_fp - (uintptr_t)fp > 0x100000u) break;
      fp = (uintptr_t *)next_fp;
    }
    hf_log_flush_all();
  }
}

int hf_so_load_and_map(HfSoModule *mod, const char *path, const char *name) {
  memset(mod, 0, sizeof(*mod));
  snprintf(mod->name, sizeof(mod->name), "%s", name ? name : "module.so");
  snprintf(mod->path, sizeof(mod->path), "/data/app/com.miHoYo.bh3global/lib/arm64/%s", mod->name);

  FILE *fp = fopen(path, "rb");
  if (!fp) {
    hf_log_printf("[so] ERR: cannot open %s\n", path);
    return -1;
  }

  Elf64_Ehdr eh;
  if (fread(&eh, 1, sizeof(eh), fp) != sizeof(eh) ||
      memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
      eh.e_machine != EM_AARCH64 ||
      eh.e_phnum > 16) {
    hf_log_printf("[so] ERR: invalid ARM64 ELF64 header in %s\n", path);
    fclose(fp);
    return -2;
  }

  Elf64_Phdr raw_ph[16];
  fseek(fp, (long)eh.e_phoff, SEEK_SET);
  if (fread(raw_ph, sizeof(Elf64_Phdr), eh.e_phnum, fp) != eh.e_phnum) {
    fclose(fp);
    return -3;
  }

  /* Collect PT_LOAD / PT_DYNAMIC and reserve 1 trailing 4 KB RX cave for svc #0 trampolines */
  size_t max_end = 0;
  mod->phnum = 0;
  for (int i = 0; i < eh.e_phnum; i++) {
    mod->phdr[mod->phnum++] = raw_ph[i];
    if (raw_ph[i].p_type == PT_LOAD) {
      size_t seg_end = (size_t)(raw_ph[i].p_vaddr + raw_ph[i].p_memsz);
      if (seg_end > max_end) max_end = seg_end;
    } else if (raw_ph[i].p_type == PT_DYNAMIC) {
      mod->dyn_va = (uintptr_t)raw_ph[i].p_vaddr;
    }
  }

  mod->svc_cave_va = ALIGN_UP(max_end, 0x1000);
  mod->load_size   = mod->svc_cave_va + 0x1000;
  hf_log_printf("[so] Loading %s: span=%.2f MB (e_entry=0x%lx e_flags=0x%x)\n",
                mod->name, (double)mod->load_size / (1024.0 * 1024.0),
                (unsigned long)eh.e_entry, (unsigned)eh.e_flags);

  void *buf = memalign(0x1000, mod->load_size);
  if (!buf) {
    hf_log_printf("[so] ERR: OOM allocating %.2f MB for %s\n",
                  (double)mod->load_size / (1024.0 * 1024.0), mod->name);
    fclose(fp);
    return -4;
  }
  memset(buf, 0, mod->load_size);
  mod->load_base = (uintptr_t)buf;

  void *fbuf = malloc(2u << 20);
  if (fbuf) setvbuf(fp, fbuf, _IOFBF, 2u << 20);
  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || p->p_filesz == 0) continue;
    fseek(fp, (long)p->p_offset, SEEK_SET);
    size_t got = fread((uint8_t *)mod->load_base + p->p_vaddr, 1, (size_t)p->p_filesz, fp);
    if (got != (size_t)p->p_filesz) {
      hf_log_printf("[so] ERR: short read PT_LOAD[%d] (%zu/%zu)\n", i, got, (size_t)p->p_filesz);
      free(buf);
      fclose(fp);
      free(fbuf);
      return -5;
    }
  }
  fclose(fp);
  free(fbuf);

  /* Reserve ASLR code-memory VA range */
  virtmemLock();
  void *vbase = virtmemFindCodeMemory(mod->load_size, 0x1000);
  mod->load_memrv = vbase ? virtmemAddReservation(vbase, mod->load_size) : NULL;
  virtmemUnlock();
  if (!vbase) {
    hf_log_printf("[so] ERR: virtmemFindCodeMemory(%.2f MB) failed\n",
                  (double)mod->load_size / (1024.0 * 1024.0));
    free(buf);
    return -6;
  }
  mod->load_virtbase = (uintptr_t)vbase;

  /* Register mod in g_so_list BEFORE libil2cpp.so pre-finalize decryptor so
   * dladdr() and /proc/self/maps can find libil2cpp.so immediately. */
  mod->next = NULL;
  if (!g_so_list) g_so_list = mod;
  else {
    HfSoModule *t = g_so_list;
    while (t->next) t = t->next;
    t->next = mod;
  }

  /* Pre-finalize decrypt libil2cpp.so:
   *  1) Pure-C bit-exact page-alternating XOR 0x70 (matches libil2cpp CRCs 3/3)
   *  2) libanort.so g_acf_array[27] for .dynstr (no libanort init_array needed) */
  if (strcmp(mod->name, "libil2cpp.so") == 0 && mod->load_size > 0x1047c540u) {
    uint8_t *base = (uint8_t *)mod->load_base;
    int m1 = (memcmp(base + 0x103fc100u, "#U#I#N#F#P#A#F#", 15) == 0);
    int m2 = (memcmp(base + 0x103fc410u, "#E#R#A#G#D#L#J#", 15) == 0);
    uint32_t before = *(uint32_t *)(base + 0x5f27d34u);
    if (m1) {
      for (int si = 0; si < 3; si++) {
        const uint8_t *ent = base + 0x103fc114u + (size_t)si * 0x2cu;
        uint32_t sva = 0, ssz = 0;
        memcpy(&sva, ent + 16, 4);
        memcpy(&ssz, ent + 24, 4);
        if ((size_t)sva + (size_t)ssz <= mod->load_size) {
          bh3_xor_section_0x70(base + sva, sva, ssz);
          hf_log_printf("[il2cpp-dec] sec[%d] '%.12s' va=0x%x sz=0x%x XOR 0x70 OK\n",
                        si, (const char *)ent, sva, ssz);
        }
      }
    }
    uint64_t *acf = (uint64_t *)hf_so_resolve_external("g_acf_array");
    if (m2 && acf && acf[27]) {
      typedef int (*Acf27Fn)(void *hdr44, void *entries, uint32_t count, void *base, int mode);
      uint8_t d2[48];
      memcpy(d2, base + 0x103fc428u, 44);
      hf_log_printf("[il2cpp-dec] dynstr BEFORE: '%.24s' '%.24s'\n",
                    (const char *)(base + 0x7238u + 0x39u),
                    (const char *)(base + 0x7238u + 0x4bu));
      int r27 = ((Acf27Fn)(uintptr_t)acf[27])(d2, base + 0x103fc454u, 168, base, 0);
      hf_log_printf("[il2cpp-dec] acf[27] returned %d, dynstr AFTER: '%.24s' '%.24s'\n",
                    r27,
                    (const char *)(base + 0x7238u + 0x39u),
                    (const char *)(base + 0x7238u + 0x4bu));
    }
    *(uint8_t *)(base + 0x1047c53cu) = 1;
    hf_log_printf("[il2cpp-dec] DONE: insn@5f27d34: 0x%08x -> 0x%08x (expected 0xa9bd7bfd)\n",
                  before, *(uint32_t *)(base + 0x5f27d34u));
    hf_log_flush_all();
  }

  /* Emit per-module svc #0 trampoline bridge and patch all raw svc #0 instructions */
  {
    bh3_svc_emit_module_bridge((uint32_t *)(mod->load_base + mod->svc_cave_va));
    int n_patched = 0, n_skipped = 0;
    for (int i = 0; i < mod->phnum; i++) {
      const Elf64_Phdr *p = &mod->phdr[i];
      if (p->p_type != PT_LOAD || !(p->p_flags & PF_X) || p->p_filesz < 4) continue;
      size_t cnt = p->p_filesz / 4;
      uint32_t *ins = (uint32_t *)(mod->load_base + p->p_vaddr);
      for (size_t k = 0; k < cnt; k++) {
        if (ins[k] == 0xD4000001u) { /* svc #0 */
          uintptr_t pc = p->p_vaddr + k * 4;
          int64_t diff = (int64_t)mod->svc_cave_va - (int64_t)pc;
          if (diff > -130000000LL && diff < 130000000LL) {
            ins[k] = 0x94000000u | ((uint32_t)(diff >> 2) & 0x03FFFFFFu); /* bl svc_cave */
            n_patched++;
          } else {
            ins[k] = 0xD503201Fu; /* fallback nop if out of +-128 MB branch range */
            n_skipped++;
          }
        }
      }
    }
    if (n_patched > 0 || n_skipped > 0) {
      hf_log_printf("[so] %s: patched %d svc #0 -> trampoline (nop=%d)\n",
                    mod->name, n_patched, n_skipped);
    }
  }
  patch_cntvct_to_cntpct(mod);

  /* Guarded Monitor::TryEnter bogus-pointer sanitizer for libil2cpp.so */
  if (strstr(mod->name, "libil2cpp") != NULL && mod->load_size > 0x5ec8c04u) {
    static const struct { uint32_t off; uint32_t word; const char *what; } kMonGuards[4] = {
      { 0x5ec8bf0u, 0xAA1F03E0u, "mov x0, xzr" },
      { 0x5ec8bf4u, 0x9402344Bu, "bl 5f55d20" },
      { 0x5ec8bf8u, 0xD5033BBFu, "dmb ish" },
      { 0x5ec8bfcu, 0xB40003C0u, "cbz x0, 5ec8c74" },
    };
    int ok = 1;
    for (int i = 0; i < 4; i++) {
      uint32_t got = *(const uint32_t *)(mod->load_base + kMonGuards[i].off);
      if (got != kMonGuards[i].word) {
        hf_log_printf("[il2cpp/ERR] mon guard %d/4 failed @ 0x%x exp=0x%08x got=0x%08x (%s)\n",
                      i + 1, kMonGuards[i].off, kMonGuards[i].word, got, kMonGuards[i].what);
        ok = 0;
        break;
      }
    }
    const uint32_t cave_va = 0x5876100u;
    uint32_t *cave = (uint32_t *)(mod->load_base + cave_va);
    if (ok) {
      for (int i = 0; i < 10; i++) {
        if (cave[i] != 0x00000000u) {
          hf_log_printf("[il2cpp/ERR] mon cave word %d @ 0x%x not zero (0x%08x)\n",
                        i, cave_va + (uint32_t)(i * 4), cave[i]);
          ok = 0;
          break;
        }
      }
    }
    if (ok) {
      cave[0] = 0xD5033BBFu; /* dmb ish */
      cave[1] = 0xB40000C0u; /* cbz x0, +24 -> cave[7] */
      cave[2] = 0xF140401Fu; /* cmp x0, #0x10, lsl #12 (0x10000) */
      cave[3] = 0x54000082u; /* b.hs +16 -> cave[7] */
      cave[4] = 0x58000091u; /* ldr x17, [pc, #16] -> &cave[8] */
      cave[5] = 0xD61F0220u; /* br x17 */
      cave[6] = 0xD503201Fu; /* nop */
      cave[7] = 0xD65F03C0u; /* ret */
      uintptr_t thunk = bh3_monitor_fix_thunk_addr();
      memcpy(&cave[8], &thunk, sizeof(thunk));

      uint32_t *site = (uint32_t *)(mod->load_base + 0x5ec8bf8u);
      int64_t diff = (int64_t)cave_va - (int64_t)0x5ec8bf8LL;
      *site = 0x94000000u | ((uint32_t)(diff >> 2) & 0x03FFFFFFu); /* bl 0x5876100 */
      armDCacheFlush(cave, 40);
      armDCacheFlush(site, 4);
      hf_log_printf("[il2cpp] Patched Monitor::TryEnter bogus-ptr guard @ 0x5ec8bf8 -> cave 0x%x (4/4 guards OK)\n",
                    cave_va);
    }
  }

  /* Skip redundant 19.6s CopyDirectory(assets/bin/Data/Managed -> files/il2cpp) on boot
   * when the extracted metadata, resources, and mono config already exist on SD card. */
  if (strstr(mod->name, "libunity") != NULL && mod->load_size > 0x1181800u) {
    char p_meta[640], p_res[640], p_cfg[640];
    struct stat st_meta, st_res, st_cfg;
    int cached = (hf_root_path(p_meta, sizeof(p_meta), "files/il2cpp/Metadata/global-metadata.dat") == 0 &&
                  stat(p_meta, &st_meta) == 0 && st_meta.st_size >= 60000000 &&
                  hf_root_path(p_res, sizeof(p_res), "files/il2cpp/Resources/mscorlib.dll-resources.dat") == 0 &&
                  stat(p_res, &st_res) == 0 && st_res.st_size > 0 &&
                  hf_root_path(p_cfg, sizeof(p_cfg), "files/il2cpp/etc/mono/config") == 0 &&
                  stat(p_cfg, &st_cfg) == 0 && st_cfg.st_size > 0);
    if (cached) {
      static const struct { uint32_t off; uint32_t word; const char *what; } kIl2cppGuards[3] = {
        { 0x11817f4u, 0x52800022u, "mov w2, #1" },
        { 0x11817f8u, 0x94271fb6u, "bl CopyDirectory" },
        { 0x11817fcu, 0x370003e0u, "tbnz w0, #0, ok" },
      };
      int ok = 1;
      for (int i = 0; i < 3; i++) {
        uint32_t got = *(const uint32_t *)(mod->load_base + kIl2cppGuards[i].off);
        if (got != kIl2cppGuards[i].word) {
          hf_log_printf("[unity/ERR] il2cpp skip guard %d/3 failed @ 0x%x exp=0x%08x got=0x%08x (%s)\n",
                        i + 1, kIl2cppGuards[i].off, kIl2cppGuards[i].word, got, kIl2cppGuards[i].what);
          ok = 0;
          break;
        }
      }
      if (ok) {
        uint32_t *site = (uint32_t *)(mod->load_base + 0x11817f8u);
        *site = 0x52800020u; /* mov w0, #1 */
        armDCacheFlush(site, 4);
        hf_log_printf("[unity] Patched skip il2cpp CopyDirectory @ 0x11817f8 (cached on SD, 3/3 guards OK)\n");
      }
    }
  }

  /* Parse PT_DYNAMIC directly (works on stripped ELFs like libUE4.so) */
  if (mod->dyn_va && mod->dyn_va < mod->load_size) {
    const Elf64_Dyn *dyn = (const Elf64_Dyn *)(mod->load_base + mod->dyn_va);
    for (; dyn->d_tag != DT_NULL; dyn++) {
      switch (dyn->d_tag) {
        case DT_STRTAB:       mod->strtab_va   = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_STRSZ:        mod->strsz       = (size_t)dyn->d_un.d_val; break;
        case DT_SYMTAB:       mod->symtab_va   = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_RELA:         mod->rela_va     = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_RELASZ:       mod->relasz      = (size_t)dyn->d_un.d_val; break;
        case DT_JMPREL:       mod->jmprel_va   = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_PLTRELSZ:     mod->pltrelsz    = (size_t)dyn->d_un.d_val; break;
        case DT_INIT:         mod->init_va     = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_INIT_ARRAY:   mod->init_arr_va = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_INIT_ARRAYSZ: mod->init_arr_sz = (size_t)dyn->d_un.d_val; break;
        case DT_RELR:
        case DT_ANDROID_RELR: mod->relr_va     = (uintptr_t)dyn->d_un.d_ptr; break;
        case DT_RELRSZ:
        case DT_ANDROID_RELRSZ: mod->relrsz    = (size_t)dyn->d_un.d_val; break;
        default: break;
      }
    }
  }
  mod->num_syms = estimate_num_syms(mod);

  /* Apply relocations against load_virtbase */
  int unresolved = 0;
  const Elf64_Sym *syms = (const Elf64_Sym *)(mod->load_base + mod->symtab_va);
  const char *strtab = (const char *)(mod->load_base + mod->strtab_va);

  if (mod->rela_va && mod->relasz) {
    const Elf64_Rela *rela = (const Elf64_Rela *)(mod->load_base + mod->rela_va);
    size_t n = mod->relasz / sizeof(Elf64_Rela);
    for (size_t i = 0; i < n; i++) {
      if (rela[i].r_offset + 8 > mod->load_size) continue;
      uint64_t *slot = (uint64_t *)(mod->load_base + rela[i].r_offset);
      uint32_t type = ELF64_R_TYPE(rela[i].r_info);
      uint32_t sidx = ELF64_R_SYM(rela[i].r_info);

      if (type == R_AARCH64_RELATIVE) {
        uintptr_t add = (uintptr_t)rela[i].r_addend;
        *slot = (uint64_t)(mod->load_virtbase + add);
      } else if (type == R_AARCH64_GLOB_DAT || type == R_AARCH64_ABS64) {
        if (syms[sidx].st_shndx != SHN_UNDEF) {
          *slot = (uint64_t)(mod->load_virtbase + syms[sidx].st_value + rela[i].r_addend);
        } else {
          const char *sname = strtab + syms[sidx].st_name;
          void *addr = resolve_sym_global(sname);
          if (addr) *slot = (uint64_t)addr + (uint64_t)rela[i].r_addend;
          else {
            if (unresolved < 32) hf_log_printf("[so/UNRES] %s (GLOB/ABS): %s\n", mod->name, sname);
            unresolved++;
          }
        }
      }
    }
  }

  if (mod->jmprel_va && mod->pltrelsz) {
    const Elf64_Rela *plt = (const Elf64_Rela *)(mod->load_base + mod->jmprel_va);
    size_t n = mod->pltrelsz / sizeof(Elf64_Rela);
    for (size_t i = 0; i < n; i++) {
      if (plt[i].r_offset + 8 > mod->load_size) continue;
      uint64_t *slot = (uint64_t *)(mod->load_base + plt[i].r_offset);
      uint32_t sidx = ELF64_R_SYM(plt[i].r_info);
      if (syms[sidx].st_shndx != SHN_UNDEF) {
        *slot = (uint64_t)(mod->load_virtbase + syms[sidx].st_value + plt[i].r_addend);
      } else {
        const char *sname = strtab + syms[sidx].st_name;
        void *addr = resolve_sym_global(sname);
        if (addr) *slot = (uint64_t)addr;
        else {
          if (unresolved < 32) hf_log_printf("[so/UNRES] %s (PLT): %s\n", mod->name, sname);
          unresolved++;
        }
      }
    }
  }

  if (mod->relr_va && mod->relrsz) {
    process_relr(mod, (const Elf64_Xword *)(mod->load_base + mod->relr_va), mod->relrsz);
  }

  /* Bionic TLS handles stack canaries cleanly without binary patching. */
  hf_log_printf("[so] %s: keeping original stack-canary code (handled via Bionic TLS)\n", mod->name);

  if (strcmp(mod->name, "libunity.so") == 0 && mod->load_size > 0xeacbc0u) {
    uintptr_t dst = (uintptr_t)&bh3_unity_quit_hook;
    uint32_t stub[4];
    stub[0] = 0x58000051u; /* ldr x17, #8 */
    stub[1] = 0xD61F0220u; /* br x17 */
    memcpy(&stub[2], &dst, sizeof(dst));
    memcpy((void *)(mod->load_base + 0xeaca88u), stub, sizeof(stub));
    memcpy((void *)(mod->load_base + 0xeacaacu), stub, sizeof(stub));
    hf_log_printf("[so] libunity.so: hooked Quit @ +0xeaca88 & +0xeacaac -> bh3_unity_quit_hook\n");
  }

  if ((strcmp(mod->name, "libulua.so") == 0 || strcmp(mod->name, "libtersafe2.so") == 0) &&
      mod->svc_cave_va >= 0x80000u) {
    uintptr_t bl_va     = (strcmp(mod->name, "libulua.so") == 0) ? 0x79fbcu : 0x19fbcu;
    uintptr_t target_va = (strcmp(mod->name, "libulua.so") == 0) ? 0x7a7d0u : 0x1a7d0u;
    if (bl_va + 4 <= mod->load_size &&
        *(const uint32_t *)(mod->load_base + bl_va) == 0x94000205u &&
        *(const uint32_t *)(mod->load_base + bl_va - 8) == 0xAA1503E1u) {
      uintptr_t cave_va = mod->svc_cave_va + 0x100u;
      uint32_t *c = (uint32_t *)(mod->load_base + cave_va);
      uintptr_t commit_fn = (uintptr_t)&hf_so_commit_rwx_to_rx;
      uintptr_t real_fn   = mod->load_virtbase + target_va;
      c[0] = 0xA9BE7BFDu; /* stp x29, x30, [sp, #-32]! */
      c[1] = 0xA90107E0u; /* stp x0,  x1,  [sp, #16]   */
      c[2] = 0xAA1E03E0u; /* mov x0,  x30              */
      c[3] = 0x580000F0u; /* ldr x16, [pc, #28] -> &c[10] */
      c[4] = 0xD63F0200u; /* blr x16                   */
      c[5] = 0xA94107E0u; /* ldp x0,  x1,  [sp, #16]   */
      c[6] = 0xA8C27BFDu; /* ldp x29, x30, [sp], #32   */
      c[7] = 0x580000B0u; /* ldr x16, [pc, #20] -> &c[12] */
      c[8] = 0xD61F0200u; /* br  x16                   */
      c[9] = 0xD503201Fu; /* nop                       */
      memcpy(&c[10], &commit_fn, sizeof(commit_fn));
      memcpy(&c[12], &real_fn,   sizeof(real_fn));
      int64_t diff = (int64_t)cave_va - (int64_t)bl_va;
      *(uint32_t *)(mod->load_base + bl_va) = 0x94000000u | ((uint32_t)(diff >> 2) & 0x03FFFFFFu);
      hf_log_printf("[so] %s: hooked pre-ctor W^X commit @ +0x%lx -> cave +0x%lx (real +0x%lx)\n",
                    mod->name, (unsigned long)bl_va, (unsigned long)cave_va, (unsigned long)target_va);
    }
  }

  /* Finalize RX/RW memory permissions on Horizon OS */
  so_finalize_mapping(mod);

  hf_log_printf("[so] READY %s @ 0x%lx (span=%.2f MB, init_array=%zu, unresolved=%d)\n",
                mod->name, (unsigned long)mod->load_virtbase,
                (double)mod->load_size / (1024.0 * 1024.0),
                mod->init_arr_sz / sizeof(void *), unresolved);
  return 0;
}

int hf_so_run_init_array(HfSoModule *mod) {
  if (!mod || !mod->finalized)
    return 0;
  typedef void (*InitFn)(void);
  if (mod->init_va && strcmp(mod->name, "libil2cpp.so") != 0) {
    InitFn init_fn = (InitFn)(mod->load_virtbase + mod->init_va);
    hf_log_printf("[so] Running DT_INIT for %s @ +0x%lx...\n",
                  mod->name, (unsigned long)mod->init_va);
    hf_log_flush_all();
    init_fn();
    hf_log_printf("[so] Finished DT_INIT for %s!\n", mod->name);
    hf_log_flush_all();
  } else if (mod->init_va) {
    hf_log_printf("[so] Skipping DT_INIT for %s @ +0x%lx (pre-decrypted)\n",
                  mod->name, (unsigned long)mod->init_va);
  }
  if (!mod->init_arr_va || !mod->init_arr_sz)
    return 0;
  const InitFn *arr = (const InitFn *)(mod->load_virtbase + mod->init_arr_va);
  size_t n = mod->init_arr_sz / sizeof(InitFn);
  hf_log_printf("[so] Running %zu init_array ctors for %s...\n", n, mod->name);
  for (size_t i = 0; i < n; i++) {
    uintptr_t fn = (uintptr_t)arr[i];
    if (!fn || fn == (uintptr_t)-1) continue;
    if (n <= 16 || i < 5 || (i % 100 == 0) || i == n - 1) {
      hf_log_printf("[so]   ctor[%zu/%zu] -> %s+0x%lx\n",
                    i, n, mod->name, (unsigned long)(fn - mod->load_virtbase));
    }
    arr[i]();
  }
  hf_log_printf("[so] Finished all %zu init_array ctors for %s!\n", n, mod->name);
  return 0;
}

struct dl_phdr_info_bionic {
  Elf64_Addr dlpi_addr;
  const char *dlpi_name;
  const Elf64_Phdr *dlpi_phdr;
  Elf64_Half dlpi_phnum;
};

int hf_so_dl_iterate_phdr(int (*cb)(void *info, size_t size, void *data), void *data) {
  if (!cb) return 0;
  int ret = 0;
  for (HfSoModule *m = g_so_list; m; m = m->next) {
    struct dl_phdr_info_bionic info;
    info.dlpi_addr = (Elf64_Addr)(m->finalized ? m->load_virtbase : m->load_base);
    info.dlpi_name = m->path[0] ? m->path : m->name;
    info.dlpi_phdr = m->phdr;
    info.dlpi_phnum = (Elf64_Half)m->phnum;
    ret = cb(&info, sizeof(info), data);
    if (ret) break;
  }
  return ret;
}

typedef struct {
  const char *dli_fname;
  void       *dli_fbase;
  const char *dli_sname;
  void       *dli_saddr;
} HfDlInfo;

int hf_so_dladdr(const void *addr, void *info) {
  HfDlInfo *di = (HfDlInfo *)info;
  if (di) memset(di, 0, sizeof(*di));
  if (!addr || !di) return 0;
  uintptr_t p = (uintptr_t)addr;
  for (HfSoModule *m = g_so_list; m; m = m->next) {
    uintptr_t b = m->finalized ? m->load_virtbase : m->load_base;
    if (p >= b && p < b + m->load_size) {
      di->dli_fname = m->path[0] ? m->path : m->name;
      di->dli_fbase = (void *)b;
      di->dli_sname = NULL;
      di->dli_saddr = NULL;
      return 1;
    }
  }
  return 0;
}

int hf_so_format_proc_maps(char *buf, size_t cap) {
  if (!buf || cap == 0) return 0;
  size_t off = 0;
  buf[0] = '\0';
  for (HfSoModule *m = g_so_list; m; m = m->next) {
    uintptr_t base = m->finalized ? m->load_virtbase : m->load_base;
    for (int i = 0; i < m->phnum; i++) {
      const Elf64_Phdr *p = &m->phdr[i];
      if (p->p_type != PT_LOAD || p->p_memsz == 0) continue;
      uintptr_t s = base + (uintptr_t)(p->p_vaddr & ~0xFFFull);
      uintptr_t e = base + ALIGN_UP((uintptr_t)(p->p_vaddr + p->p_memsz), 0x1000);
      unsigned long pgoff = (unsigned long)(p->p_offset & ~0xFFFull);
      char pr = (p->p_flags & PF_R) ? 'r' : '-';
      char pw = (p->p_flags & PF_W) ? 'w' : '-';
      char px = (p->p_flags & PF_X) ? 'x' : '-';
      int n = snprintf(buf + off, cap - off, "%012lx-%012lx %c%c%cp %08lx 00:00 0 %s\n",
                       (unsigned long)s, (unsigned long)e, pr, pw, px, pgoff,
                       m->path[0] ? m->path : m->name);
      if (n <= 0 || (size_t)n >= cap - off) return (int)off;
      off += (size_t)n;
    }
  }
  return (int)off;
}

int hf_so_patch_code(void *dst, const void *src, size_t len) {
  if (envGetOwnProcessHandle() == INVALID_HANDLE) {
    uintptr_t daddr = (uintptr_t)dst;
    for (HfSoModule *m = g_so_list; m; m = m->next) {
      if (!m->used_codemem) continue;
      for (int i = 0; i < m->num_cm_runs; i++) {
        HfCodeMemRun *r = &m->cm_runs[i];
        if (daddr >= r->vaddr && daddr + len <= r->vaddr + r->size) {
          if (!r->is_rx) {
            memcpy(dst, src, len);
            armDCacheFlush(dst, len);
            return 0;
          }
          virtmemLock();
          void *alias = virtmemFindAslr(r->size, 0x1000);
          VirtmemReservation *rv = alias ? virtmemAddReservation(alias, r->size) : NULL;
          virtmemUnlock();
          if (!alias) return -1;
          Result rc = svcControlCodeMemory((Handle)r->handle, CodeMapOperation_MapOwner, alias, (u64)r->size, Perm_Rw);
          if (R_FAILED(rc)) {
            virtmemLock(); if (rv) virtmemRemoveReservation(rv); virtmemUnlock();
            return -2;
          }
          uint8_t *wptr = (uint8_t *)alias + (daddr - r->vaddr);
          memcpy(wptr, src, len);
          armDCacheFlush(wptr, len);
          svcControlCodeMemory((Handle)r->handle, CodeMapOperation_UnmapOwner, alias, (u64)r->size, 0);
          virtmemLock(); if (rv) virtmemRemoveReservation(rv); virtmemUnlock();
          armDCacheFlush(dst, len);
          armICacheInvalidate(dst, len);
          return 0;
        }
      }
    }
    return -3;
  }
  uintptr_t start = (uintptr_t)dst & ~0xFFFull;
  size_t maplen = ALIGN_UP(((uintptr_t)dst + len) - start, 0x1000);
  size_t off = (uintptr_t)dst - start;
  virtmemLock();
  void *alias = virtmemFindAslr(maplen, 0);
  VirtmemReservation *rv = alias ? virtmemAddReservation(alias, maplen) : NULL;
  virtmemUnlock();
  if (!alias) return -1;
  Result rc = svcMapProcessMemory(alias, envGetOwnProcessHandle(), (u64)start, maplen);
  if (R_FAILED(rc)) {
    virtmemLock(); if (rv) virtmemRemoveReservation(rv); virtmemUnlock();
    return -2;
  }
  memcpy((uint8_t *)alias + off, src, len);
  svcUnmapProcessMemory(alias, envGetOwnProcessHandle(), (u64)start, maplen);
  virtmemLock(); if (rv) virtmemRemoveReservation(rv); virtmemUnlock();
  armDCacheFlush(dst, len);
  armICacheInvalidate(dst, len);
  return 0;
}

void hf_so_hook_arm64(uintptr_t addr, uintptr_t dst) {
  if (!addr) return;
  uint32_t stub[4];
  stub[0] = 0x58000051u; /* ldr x17, #8 */
  stub[1] = 0xD61F0220u; /* br x17 */
  memcpy(&stub[2], &dst, sizeof(dst));
  hf_so_patch_code((void *)addr, stub, sizeof(stub));
}

/* =========================================================================
 * Executable CodeMemory-backed mmap / mprotect / munmap (for self-unpacking
 * ELF loaders like libulua.so DT_INIT @ 0x7b238)
 * ========================================================================= */
#define HF_MAX_EXEC_MMAPS 8

typedef struct {
  int                 in_use;
  uintptr_t           backing;
  uintptr_t           virt;
  size_t              user_size;
  size_t              total_size;
  VirtmemReservation *memrv;
  uint8_t            *is_x_page;
  int                 used_codemem;
  uint32_t            cave_handle;
  int                 num_cm_runs;
  HfCodeMemRun        cm_runs[HF_MAX_CM_RUNS];
} HfExecMmap;

static HfExecMmap g_exec_mmaps[HF_MAX_EXEC_MMAPS];
static Mutex      g_exec_mmap_mtx = 0;
static volatile int g_exec_mmap_mode = 0;

void hf_so_set_exec_mmap_mode(int enabled) {
  __atomic_store_n(&g_exec_mmap_mode, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

int hf_so_get_exec_mmap_mode(void) {
  return __atomic_load_n(&g_exec_mmap_mode, __ATOMIC_ACQUIRE);
}

static int exec_mmap_map_cm_runs(HfExecMmap *em, const uint8_t *src_data) {
  const size_t user_pages = em->user_size / 0x1000;
  em->num_cm_runs = 0;
  size_t pg = 0;
  while (pg < user_pages) {
    int want_x = em->is_x_page[pg];
    size_t run_end = pg;
    while (run_end < user_pages && em->is_x_page[run_end] == want_x)
      run_end++;
    if (em->num_cm_runs >= HF_MAX_CM_RUNS) {
      hf_log_printf("[exec_mmap/ERR] too many CodeMemory runs (>%d)\n", HF_MAX_CM_RUNS);
      return -1;
    }
    void *src = (uint8_t *)em->backing + pg * 0x1000;
    void *dst = (uint8_t *)em->virt + pg * 0x1000;
    u64 sz = (u64)(run_end - pg) * 0x1000;
    Handle h = INVALID_HANDLE;
    Result rc = svcCreateCodeMemory(&h, src, sz);
    if (R_FAILED(rc)) {
      hf_log_printf("[exec_mmap/ERR] svcCreateCodeMemory failed: 0x%08x\n", rc);
      return -1;
    }
    if (want_x) {
      if (src_data) {
        virtmemLock();
        void *rw_alias = virtmemFindAslr((size_t)sz, 0x1000);
        VirtmemReservation *rrv = rw_alias ? virtmemAddReservation(rw_alias, (size_t)sz) : NULL;
        virtmemUnlock();
        if (rw_alias && R_SUCCEEDED(svcControlCodeMemory(h, CodeMapOperation_MapOwner, rw_alias, sz, Perm_Rw))) {
          memcpy(rw_alias, src_data + pg * 0x1000, (size_t)sz);
          armDCacheFlush(rw_alias, (size_t)sz);
          svcControlCodeMemory(h, CodeMapOperation_UnmapOwner, rw_alias, sz, 0);
        }
        virtmemLock(); if (rrv) virtmemRemoveReservation(rrv); virtmemUnlock();
      }
      rc = svcControlCodeMemory(h, CodeMapOperation_MapSlave, dst, sz, Perm_Rx);
    } else {
      rc = svcControlCodeMemory(h, CodeMapOperation_MapOwner, dst, sz, Perm_Rw);
      if (R_SUCCEEDED(rc) && src_data) {
        memcpy(dst, src_data + pg * 0x1000, (size_t)sz);
        armDCacheFlush(dst, (size_t)sz);
      }
    }
    if (R_FAILED(rc)) {
      svcCloseHandle(h);
      hf_log_printf("[exec_mmap/ERR] svcControlCodeMemory(x=%d) failed: 0x%08x\n", want_x, rc);
      return -1;
    }
    em->cm_runs[em->num_cm_runs].handle = (uint32_t)h;
    em->cm_runs[em->num_cm_runs].vaddr  = (uintptr_t)dst;
    em->cm_runs[em->num_cm_runs].size   = (size_t)sz;
    em->cm_runs[em->num_cm_runs].is_rx  = want_x;
    em->num_cm_runs++;
    pg = run_end;
  }
  return 0;
}

static void exec_mmap_release_locked(HfExecMmap *em) {
  if (!em->in_use) return;
  if (em->used_codemem) {
    for (int i = 0; i < em->num_cm_runs; i++) {
      HfCodeMemRun *r = &em->cm_runs[i];
      svcControlCodeMemory((Handle)r->handle,
                           r->is_rx ? CodeMapOperation_UnmapSlave : CodeMapOperation_UnmapOwner,
                           (void *)r->vaddr, (u64)r->size, 0);
      svcCloseHandle((Handle)r->handle);
    }
    em->num_cm_runs = 0;
    if (em->cave_handle != INVALID_HANDLE && em->cave_handle != 0) {
      svcControlCodeMemory((Handle)em->cave_handle, CodeMapOperation_UnmapSlave,
                           (void *)(em->virt + em->user_size), 0x1000, 0);
      svcCloseHandle((Handle)em->cave_handle);
      em->cave_handle = 0;
    }
  } else {
    svcUnmapProcessCodeMemory(envGetOwnProcessHandle(),
                              (u64)em->virt, (u64)em->backing, em->total_size);
  }
  if (em->memrv) {
    virtmemLock();
    virtmemRemoveReservation(em->memrv);
    virtmemUnlock();
    em->memrv = NULL;
  }
  free(em->is_x_page);
  em->is_x_page = NULL;
  free((void *)em->backing);
  em->backing = 0;
  em->virt = 0;
  em->user_size = 0;
  em->total_size = 0;
  em->in_use = 0;
}

static void patch_svc_and_cntvct_range(uintptr_t virt_base, uintptr_t range_virt,
                                       size_t range_sz, uintptr_t cave_virt,
                                       const char *tag) {
  int n_svc = 0, n_cntvct = 0;
  uint32_t *ins = (uint32_t *)range_virt;
  size_t cnt = range_sz / 4;
  for (size_t k = 0; k < cnt; k++) {
    uint32_t w = ins[k];
    if (w == 0xD4000001u) { /* svc #0 */
      uintptr_t pc = range_virt + k * 4;
      int64_t diff = (int64_t)cave_virt - (int64_t)pc;
      if (diff > -130000000LL && diff < 130000000LL) {
        ins[k] = 0x94000000u | ((uint32_t)(diff >> 2) & 0x03FFFFFFu);
      } else {
        ins[k] = 0xD503201Fu; /* nop fallback */
      }
      n_svc++;
    } else if ((w & 0xFFFFFFE0u) == 0xD53BE040u) { /* mrs xN, cntvct_el0 */
      ins[k] = 0xD53BE020u | (w & 0x1Fu); /* cntpct_el0 */
      n_cntvct++;
    }
  }
  if (n_svc > 0 || n_cntvct > 0) {
    hf_log_printf("[so_mprotect] %s: patched unpacked svc=%d cntvct=%d in +0x%lx..+0x%lx\n",
                  tag ? tag : "mod", n_svc, n_cntvct,
                  (unsigned long)(range_virt - virt_base),
                  (unsigned long)(range_virt + range_sz - virt_base));
  }
}

static Result switch_reprotect_code_range(Handle proc, uintptr_t virt_base,
                                          uintptr_t backing_base, uintptr_t cave_virt,
                                          uintptr_t pg_addr, size_t pg_sz,
                                          uint32_t target_perm, uintptr_t caller_pc,
                                          const char *tag, int *out_remapped) {
  uintptr_t cur = pg_addr;
  uintptr_t pg_end = pg_addr + pg_sz;
  while (cur < pg_end) {
    MemoryInfo mi;
    u32 pi = 0;
    Result rc = svcQueryMemory(&mi, &pi, (u64)cur);
    if (R_FAILED(rc)) return rc;

    uintptr_t sub_end = (uintptr_t)(mi.addr + mi.size);
    if (sub_end > pg_end) sub_end = pg_end;
    if (sub_end <= cur) return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    size_t sub_sz = sub_end - cur;
    uintptr_t sub_backing = backing_base + (cur - virt_base);

    if (target_perm == Perm_Rw) {
      if (mi.perm != Perm_Rw) {
        rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, Perm_Rw);
        if (R_FAILED(rc)) {
          if (caller_pc >= cur && caller_pc < sub_end) {
            hf_log_printf("[so_mprotect/ERR] %s: refusing to unmap active PC +0x%lx..+0x%lx\n",
                          tag ? tag : "mod",
                          (unsigned long)(cur - virt_base),
                          (unsigned long)(sub_end - virt_base));
            return MAKERESULT(Module_Libnx, LibnxError_BadInput);
          }
          armDCacheFlush((void *)cur, sub_sz);
          rc = svcUnmapProcessCodeMemory(proc, (u64)cur, (u64)sub_backing, (u64)sub_sz);
          if (R_SUCCEEDED(rc))
            rc = svcMapProcessCodeMemory(proc, (u64)cur, (u64)sub_backing, (u64)sub_sz);
          if (R_SUCCEEDED(rc))
            rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, Perm_Rw);
          if (R_FAILED(rc)) return rc;
          if (out_remapped) (*out_remapped)++;
        }
      }
    } else if (target_perm == Perm_R) {
      if (mi.perm != Perm_R && mi.perm != Perm_Rw) {
        rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, Perm_R);
        if (R_FAILED(rc)) return rc;
      }
    } else if (target_perm == Perm_Rx) {
      if (mi.perm != Perm_Rx) {
        if (mi.perm == Perm_Rw) {
          if (caller_pc >= cur && caller_pc < sub_end) {
            hf_log_printf("[so_mprotect/ERR] %s: refusing to unmap active PC +0x%lx..+0x%lx\n",
                          tag ? tag : "mod",
                          (unsigned long)(cur - virt_base),
                          (unsigned long)(sub_end - virt_base));
            return MAKERESULT(Module_Libnx, LibnxError_BadInput);
          }
          if (cave_virt != 0)
            patch_svc_and_cntvct_range(virt_base, cur, sub_sz, cave_virt, tag);
          armDCacheFlush((void *)cur, sub_sz);
          rc = svcUnmapProcessCodeMemory(proc, (u64)cur, (u64)sub_backing, (u64)sub_sz);
          if (R_SUCCEEDED(rc))
            rc = svcMapProcessCodeMemory(proc, (u64)cur, (u64)sub_backing, (u64)sub_sz);
          if (R_SUCCEEDED(rc))
            rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, Perm_Rx);
          if (R_FAILED(rc)) return rc;
          if (out_remapped) (*out_remapped)++;
          armICacheInvalidate((void *)cur, sub_sz);
        } else {
          rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, Perm_Rx);
          if (R_FAILED(rc) && (caller_pc < cur || caller_pc >= sub_end)) {
            armDCacheFlush((void *)cur, sub_sz);
            rc = svcUnmapProcessCodeMemory(proc, (u64)cur, (u64)sub_backing, (u64)sub_sz);
            if (R_SUCCEEDED(rc))
              rc = svcMapProcessCodeMemory(proc, (u64)cur, (u64)sub_backing, (u64)sub_sz);
            if (R_SUCCEEDED(rc))
              rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, Perm_Rx);
            if (R_SUCCEEDED(rc) && out_remapped) (*out_remapped)++;
          }
          if (R_FAILED(rc)) return rc;
          armICacheInvalidate((void *)cur, sub_sz);
        }
      }
    } else {
      rc = svcSetProcessMemoryPermission(proc, (u64)cur, (u64)sub_sz, target_perm);
      if (R_FAILED(rc)) return rc;
    }

    cur = sub_end;
  }
  return 0;
}

static void hf_so_commit_rwx_to_rx(uintptr_t caller_pc) {
  mutexLock(&g_exec_mmap_mtx);
  HfSoModule *mod = hf_so_find_by_addr((void *)caller_pc);
  if (mod && mod->finalized && !mod->used_codemem &&
      envGetOwnProcessHandle() != INVALID_HANDLE &&
      mod->rwx_pending_end > mod->rwx_pending_start) {
    uintptr_t start = mod->rwx_pending_start;
    size_t    sz    = mod->rwx_pending_end - start;
    int remapped = 0;
    Result rc = switch_reprotect_code_range(
        envGetOwnProcessHandle(),
        mod->load_virtbase,
        mod->load_base,
        mod->svc_cave_va ? (mod->load_virtbase + mod->svc_cave_va) : 0,
        start, sz, Perm_Rx, caller_pc, mod->name, &remapped);
    hf_log_printf("[so_wx] %s: pre-ctor commit +0x%lx..+0x%lx -> RX (remap=%d) rc=0x%08x\n",
                  mod->name,
                  (unsigned long)(start - mod->load_virtbase),
                  (unsigned long)(start + sz - mod->load_virtbase),
                  remapped, rc);
    hf_log_flush_all();
    mod->rwx_pending_start = 0;
    mod->rwx_pending_end   = 0;
  }
  mutexUnlock(&g_exec_mmap_mtx);
}

void *hf_so_exec_mmap(size_t len, int prot) {
  if (len == 0) return NULL;
  size_t user_size = ALIGN_UP(len, 0x1000);
  size_t total_size = user_size + 0x1000;
  size_t user_pages = user_size / 0x1000;

  mutexLock(&g_exec_mmap_mtx);
  int slot = -1;
  for (int i = 0; i < HF_MAX_EXEC_MMAPS; i++) {
    if (!g_exec_mmaps[i].in_use) { slot = i; break; }
  }
  if (slot < 0) {
    mutexUnlock(&g_exec_mmap_mtx);
    hf_log_printf("[exec_mmap/ERR] table full (%d)\n", HF_MAX_EXEC_MMAPS);
    return NULL;
  }

  uint8_t *backing = (uint8_t *)memalign(0x1000, total_size);
  if (!backing) {
    mutexUnlock(&g_exec_mmap_mtx);
    hf_log_printf("[exec_mmap/ERR] memalign(0x%zx) failed\n", total_size);
    return NULL;
  }
  memset(backing, 0, total_size);
  bh3_svc_emit_module_bridge((uint32_t *)(backing + user_size));
  armDCacheFlush(backing, total_size);

  uint8_t *is_x_page = (uint8_t *)calloc(user_pages, 1);
  if (!is_x_page) {
    free(backing);
    mutexUnlock(&g_exec_mmap_mtx);
    return NULL;
  }
  int init_x = ((prot & 4 /* PROT_EXEC */) && !(prot & 2 /* PROT_WRITE */)) ? 1 : 0;
  if (init_x) {
    memset(is_x_page, 1, user_pages);
  }

  virtmemLock();
  void *vbase = virtmemFindCodeMemory(total_size, 0x1000);
  VirtmemReservation *memrv = vbase ? virtmemAddReservation(vbase, total_size) : NULL;
  virtmemUnlock();
  if (!vbase) {
    free(is_x_page);
    free(backing);
    mutexUnlock(&g_exec_mmap_mtx);
    hf_log_printf("[exec_mmap/ERR] virtmemFindCodeMemory(%.2f MB) failed\n",
                  (double)total_size / (1024.0 * 1024.0));
    return NULL;
  }

  HfExecMmap *em = &g_exec_mmaps[slot];
  memset(em, 0, sizeof(*em));
  em->in_use     = 1;
  em->backing    = (uintptr_t)backing;
  em->virt       = (uintptr_t)vbase;
  em->user_size  = user_size;
  em->total_size = total_size;
  em->memrv      = memrv;
  em->is_x_page  = is_x_page;

  if (envGetOwnProcessHandle() == INVALID_HANDLE) {
    em->used_codemem = 1;
    Handle cave_h = INVALID_HANDLE;
    Result rc = svcCreateCodeMemory(&cave_h, backing + user_size, 0x1000);
    if (R_FAILED(rc)) {
      hf_log_printf("[exec_mmap/ERR] cave svcCreateCodeMemory failed: 0x%08x\n", rc);
      virtmemLock(); virtmemRemoveReservation(memrv); virtmemUnlock();
      free(is_x_page); free(backing); memset(em, 0, sizeof(*em));
      mutexUnlock(&g_exec_mmap_mtx);
      return NULL;
    }
    virtmemLock();
    void *rw_alias = virtmemFindAslr(0x1000, 0x1000);
    VirtmemReservation *rrv = rw_alias ? virtmemAddReservation(rw_alias, 0x1000) : NULL;
    virtmemUnlock();
    if (rw_alias && R_SUCCEEDED(svcControlCodeMemory(cave_h, CodeMapOperation_MapOwner, rw_alias, 0x1000, Perm_Rw))) {
      memcpy(rw_alias, backing + user_size, 0x1000);
      armDCacheFlush(rw_alias, 0x1000);
      svcControlCodeMemory(cave_h, CodeMapOperation_UnmapOwner, rw_alias, 0x1000, 0);
    }
    virtmemLock(); if (rrv) virtmemRemoveReservation(rrv); virtmemUnlock();

    rc = svcControlCodeMemory(cave_h, CodeMapOperation_MapSlave,
                              (uint8_t *)vbase + user_size, 0x1000, Perm_Rx);
    if (R_FAILED(rc)) {
      svcCloseHandle(cave_h);
      hf_log_printf("[exec_mmap/ERR] cave MapSlave failed: 0x%08x\n", rc);
      virtmemLock(); virtmemRemoveReservation(memrv); virtmemUnlock();
      free(is_x_page); free(backing); memset(em, 0, sizeof(*em));
      mutexUnlock(&g_exec_mmap_mtx);
      return NULL;
    }
    em->cave_handle = (uint32_t)cave_h;

    if (exec_mmap_map_cm_runs(em, backing) != 0) {
      exec_mmap_release_locked(em);
      mutexUnlock(&g_exec_mmap_mtx);
      return NULL;
    }
  } else {
    Handle proc = envGetOwnProcessHandle();
    Result rc = svcMapProcessCodeMemory(proc, (u64)em->virt, (u64)em->backing, em->total_size);
    if (R_SUCCEEDED(rc)) {
      rc = svcSetProcessMemoryPermission(proc, (u64)em->virt, (u64)em->user_size,
                                         init_x ? Perm_Rx : Perm_Rw);
    }
    if (R_SUCCEEDED(rc)) {
      rc = svcSetProcessMemoryPermission(proc, (u64)(em->virt + em->user_size), 0x1000, Perm_Rx);
    }
    if (R_FAILED(rc)) {
      hf_log_printf("[exec_mmap/ERR] ProcessCodeMemory failed: 0x%08x\n", rc);
      svcUnmapProcessCodeMemory(proc, (u64)em->virt, (u64)em->backing, em->total_size);
      virtmemLock(); virtmemRemoveReservation(memrv); virtmemUnlock();
      free(is_x_page); free(backing); memset(em, 0, sizeof(*em));
      mutexUnlock(&g_exec_mmap_mtx);
      return NULL;
    }
  }

  armICacheInvalidate((void *)em->virt, em->total_size);
  hf_log_printf("[exec_mmap] alloc virt=0x%lx len=%.2f MB prot=0x%x (cm=%d)\n",
                (unsigned long)em->virt, (double)user_size / (1024.0 * 1024.0),
                prot, em->used_codemem);
  hf_log_flush_all();
  mutexUnlock(&g_exec_mmap_mtx);
  return (void *)em->virt;
}

int hf_so_exec_mprotect(void *addr, size_t len, int prot) {
  uintptr_t caller_pc = (uintptr_t)__builtin_return_address(0);
  uintptr_t a = (uintptr_t)addr;
  mutexLock(&g_exec_mmap_mtx);
  HfExecMmap *em = NULL;
  for (int i = 0; i < HF_MAX_EXEC_MMAPS; i++) {
    if (g_exec_mmaps[i].in_use &&
        a >= g_exec_mmaps[i].virt &&
        a < g_exec_mmaps[i].virt + g_exec_mmaps[i].user_size) {
      em = &g_exec_mmaps[i];
      break;
    }
  }
  if (!em) {
    HfSoModule *mod = hf_so_find_by_addr(addr);
    if (mod && mod->finalized && !mod->used_codemem &&
        envGetOwnProcessHandle() != INVALID_HANDLE && len > 0) {
      uintptr_t pg_addr = a & ~(uintptr_t)0xFFFu;
      uintptr_t pg_end  = ALIGN_UP(a + len, 0x1000);
      uintptr_t mod_lo  = mod->load_virtbase;
      uintptr_t mod_hi  = mod->load_virtbase + mod->load_size;
      if (pg_addr < mod_lo) pg_addr = mod_lo;
      if (pg_end > mod_hi)  pg_end  = mod_hi;
      if (pg_end > pg_addr) {
        size_t pg_sz = pg_end - pg_addr;
        uint32_t target_perm = (prot & 2 /* PROT_WRITE */) ? Perm_Rw :
                               ((prot & 4 /* PROT_EXEC */) ? Perm_Rx : Perm_R);
        const char *perm_lbl = (target_perm == Perm_Rw) ? "RW" :
                               ((target_perm == Perm_Rx) ? "RX" : "R");
        int remapped = 0;
        Result rc = switch_reprotect_code_range(
            envGetOwnProcessHandle(),
            mod->load_virtbase,
            mod->load_base,
            mod->svc_cave_va ? (mod->load_virtbase + mod->svc_cave_va) : 0,
            pg_addr, pg_sz, target_perm, caller_pc, mod->name, &remapped);
        if ((prot & 6) == 6 /* PROT_WRITE | PROT_EXEC */ && R_SUCCEEDED(rc)) {
          mod->rwx_pending_start = pg_addr;
          mod->rwx_pending_end   = pg_end;
        } else if (target_perm == Perm_Rx && R_SUCCEEDED(rc) &&
                   pg_addr <= mod->rwx_pending_start && pg_end >= mod->rwx_pending_end) {
          mod->rwx_pending_start = 0;
          mod->rwx_pending_end   = 0;
        }
        hf_log_printf("[so_mprotect] %s+0x%lx..+0x%lx prot=0x%x -> %s (remap=%d) rc=0x%08x\n",
                      mod->name,
                      (unsigned long)(pg_addr - mod_lo),
                      (unsigned long)(pg_end - mod_lo),
                      prot, perm_lbl, remapped, rc);
        if (remapped > 0 || R_FAILED(rc)) hf_log_flush_all();
        mutexUnlock(&g_exec_mmap_mtx);
        return R_SUCCEEDED(rc) ? 1 : -1;
      }
    }
    mutexUnlock(&g_exec_mmap_mtx);
    return 0;
  }
  if (len == 0) {
    mutexUnlock(&g_exec_mmap_mtx);
    return 1;
  }

  size_t user_pages = em->user_size / 0x1000;
  size_t off_start = a - em->virt;
  size_t first_pg = off_start / 0x1000;
  size_t last_pg = ALIGN_UP(off_start + len, 0x1000) / 0x1000;
  if (last_pg > user_pages) last_pg = user_pages;
  if (first_pg >= last_pg) {
    mutexUnlock(&g_exec_mmap_mtx);
    return 1;
  }

  int want_x = ((prot & 4 /* PROT_EXEC */) && !(prot & 2 /* PROT_WRITE */)) ? 1 : 0;
  int changed = 0;
  for (size_t pg = first_pg; pg < last_pg; pg++) {
    if (em->is_x_page[pg] != (uint8_t)want_x) { changed = 1; break; }
  }
  if (!changed) {
    mutexUnlock(&g_exec_mmap_mtx);
    return 1;
  }

  uintptr_t rng_addr = em->virt + first_pg * 0x1000;
  size_t    rng_sz   = (last_pg - first_pg) * 0x1000;

  if (want_x) {
    int n_svc = 0, n_cntvct = 0;
    uint32_t *ins = (uint32_t *)rng_addr;
    size_t cnt = rng_sz / 4;
    for (size_t k = 0; k < cnt; k++) {
      uint32_t w = ins[k];
      if (w == 0xD4000001u) {
        /* Only patch if this page is currently writable */
        if (!em->is_x_page[first_pg + (k * 4) / 0x1000]) {
          uintptr_t pc = first_pg * 0x1000 + k * 4;
          int64_t diff = (int64_t)em->user_size - (int64_t)pc;
          if (diff > -130000000LL && diff < 130000000LL) {
            ins[k] = 0x94000000u | ((uint32_t)(diff >> 2) & 0x03FFFFFFu);
          } else {
            ins[k] = 0xD503201Fu;
          }
          n_svc++;
        }
      } else if ((w & 0xFFFFFFE0u) == 0xD53BE040u) {
        if (!em->is_x_page[first_pg + (k * 4) / 0x1000]) {
          ins[k] = 0xD53BE020u | (w & 0x1Fu);
          n_cntvct++;
        }
      }
    }
    if (n_svc > 0 || n_cntvct > 0) {
      hf_log_printf("[exec_mprotect] patched svc=%d cntvct=%d in virt+0x%lx..+0x%lx\n",
                    n_svc, n_cntvct,
                    (unsigned long)(first_pg * 0x1000),
                    (unsigned long)(last_pg * 0x1000));
    }
    armDCacheFlush((void *)rng_addr, rng_sz);
  }

  for (size_t pg = first_pg; pg < last_pg; pg++) {
    em->is_x_page[pg] = (uint8_t)want_x;
  }

  if (!em->used_codemem) {
    int remapped = 0;
    Result rc = switch_reprotect_code_range(
        envGetOwnProcessHandle(), em->virt, em->backing,
        0 /* already patched above */,
        rng_addr, rng_sz, want_x ? Perm_Rx : Perm_Rw,
        caller_pc, "exec_mmap", &remapped);
    if (R_FAILED(rc)) {
      hf_log_printf("[exec_mprotect/ERR] switch_reprotect_code_range failed: 0x%08x\n", rc);
      mutexUnlock(&g_exec_mmap_mtx);
      return -1;
    }
  } else {
    uint8_t *snap = (uint8_t *)malloc(em->user_size);
    if (!snap) {
      hf_log_printf("[exec_mprotect/ERR] OOM snap(0x%zx)\n", em->user_size);
      mutexUnlock(&g_exec_mmap_mtx);
      return -1;
    }
    memcpy(snap, (void *)em->virt, em->user_size);
    for (int i = 0; i < em->num_cm_runs; i++) {
      HfCodeMemRun *r = &em->cm_runs[i];
      svcControlCodeMemory((Handle)r->handle,
                           r->is_rx ? CodeMapOperation_UnmapSlave : CodeMapOperation_UnmapOwner,
                           (void *)r->vaddr, (u64)r->size, 0);
      svcCloseHandle((Handle)r->handle);
    }
    em->num_cm_runs = 0;
    memcpy((void *)em->backing, snap, em->user_size);
    armDCacheFlush((void *)em->backing, em->user_size);
    int mrc = exec_mmap_map_cm_runs(em, snap);
    free(snap);
    if (mrc != 0) {
      mutexUnlock(&g_exec_mmap_mtx);
      return -1;
    }
    armICacheInvalidate((void *)em->virt, em->user_size);
  }

  hf_log_printf("[exec_mprotect] virt=0x%lx +0x%lx..+0x%lx prot=0x%x -> %s OK (runs=%d)\n",
                (unsigned long)em->virt,
                (unsigned long)(first_pg * 0x1000),
                (unsigned long)(last_pg * 0x1000),
                prot, want_x ? "RX" : "RW", em->num_cm_runs);
  hf_log_flush_all();
  mutexUnlock(&g_exec_mmap_mtx);
  return 1;
}

int hf_so_exec_munmap(void *addr, size_t len) {
  uintptr_t a = (uintptr_t)addr;
  mutexLock(&g_exec_mmap_mtx);
  for (int i = 0; i < HF_MAX_EXEC_MMAPS; i++) {
    HfExecMmap *em = &g_exec_mmaps[i];
    if (!em->in_use) continue;
    if (a == em->virt && len >= em->user_size) {
      hf_log_printf("[exec_munmap] free virt=0x%lx len=%.2f MB\n",
                    (unsigned long)em->virt, (double)em->user_size / (1024.0 * 1024.0));
      exec_mmap_release_locked(em);
      mutexUnlock(&g_exec_mmap_mtx);
      return 1;
    }
    if (a >= em->virt && a < em->virt + em->total_size) {
      mutexUnlock(&g_exec_mmap_mtx);
      return 1;
    }
  }
  mutexUnlock(&g_exec_mmap_mtx);
  return 0;
}

void hf_so_unload_all(void) {
  mutexLock(&g_exec_mmap_mtx);
  for (int i = 0; i < HF_MAX_EXEC_MMAPS; i++) {
    exec_mmap_release_locked(&g_exec_mmaps[i]);
  }
  mutexUnlock(&g_exec_mmap_mtx);

  HfSoModule *m = g_so_list;
  while (m) {
    HfSoModule *next = m->next;
    if (m->finalized) {
      if (m->used_codemem) {
        for (int i = 0; i < m->num_cm_runs; i++) {
          HfCodeMemRun *r = &m->cm_runs[i];
          svcControlCodeMemory((Handle)r->handle,
                               r->is_rx ? CodeMapOperation_UnmapSlave : CodeMapOperation_UnmapOwner,
                               (void *)r->vaddr, (u64)r->size, 0);
          svcCloseHandle((Handle)r->handle);
        }
      } else {
        svcUnmapProcessCodeMemory(hf_proc_handle(), (u64)m->load_virtbase, (u64)m->load_base, m->load_size);
      }
    }
    if (m->load_memrv) {
      virtmemLock();
      virtmemRemoveReservation(m->load_memrv);
      virtmemUnlock();
      m->load_memrv = NULL;
    }
    if (m->load_base) {
      free((void *)m->load_base);
      m->load_base = 0;
    }
    m->finalized = 0;
    m = next;
  }
  g_so_list = NULL;
}
