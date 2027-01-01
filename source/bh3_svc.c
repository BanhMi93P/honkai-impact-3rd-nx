/* bh3_svc.c -- Safe Horizon OS interceptor for raw Linux ARM64 `svc #0`
 * instructions inside libunity.so (51 sites), libil2cpp.so (8 sites), and
 * libulua.so (3 sites). Neutralizes inline anti-tamper kill/exit_group traps
 * and routes real syscalls through libc_shim. */
#include "bh3_svc.h"
#include "hf_log.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <switch.h>

extern long hf_syscall(long nr, ...);
extern void *hf_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
extern int   hf_munmap(void *addr, size_t len);
extern int   hf_mprotect(void *addr, size_t len, int prot);

/* Assembly thunk: called via `br x17` from a module's 4 KB RX bridge cave.
 * Note: x16 holds original caller LR (saved by the bridge cave), x17 is scratch.
 * Saves all caller-saved regs except x0 (return value) and calls bh3_svc_dispatch. */
__asm__(
    ".text\n"
    ".align 4\n"
    ".global bh3_svc_thunk\n"
    ".type bh3_svc_thunk, %function\n"
    "bh3_svc_thunk:\n"
    "  sub  sp, sp, #160\n"
    "  stp  x1,  x2,  [sp, #0]\n"
    "  stp  x3,  x4,  [sp, #16]\n"
    "  stp  x5,  x6,  [sp, #32]\n"
    "  stp  x7,  x8,  [sp, #48]\n"
    "  stp  x9,  x10, [sp, #64]\n"
    "  stp  x11, x12, [sp, #80]\n"
    "  stp  x13, x14, [sp, #96]\n"
    "  stp  x15, x16, [sp, #112]\n"
    "  stp  x29, x30, [sp, #128]\n"
    "  mov  x29, sp\n"
    "  /* Shuffle to bh3_svc_dispatch(nr=x8, a0=x0, a1=x1, a2=x2, a3=x3, a4=x4, a5=x5, pc=x16) */\n"
    "  mov  x7,  x16\n"
    "  mov  x6,  x5\n"
    "  mov  x5,  x4\n"
    "  mov  x4,  x3\n"
    "  mov  x3,  x2\n"
    "  mov  x2,  x1\n"
    "  mov  x1,  x0\n"
    "  mov  x0,  x8\n"
    "  bl   bh3_svc_dispatch\n"
    "  ldp  x29, x30, [sp, #128]\n"
    "  ldp  x15, x16, [sp, #112]\n"
    "  ldp  x13, x14, [sp, #96]\n"
    "  ldp  x11, x12, [sp, #80]\n"
    "  ldp  x9,  x10, [sp, #64]\n"
    "  ldp  x7,  x8,  [sp, #48]\n"
    "  ldp  x5,  x6,  [sp, #32]\n"
    "  ldp  x3,  x4,  [sp, #16]\n"
    "  ldp  x1,  x2,  [sp, #0]\n"
    "  add  sp, sp, #160\n"
    "  ret\n"
);

extern void bh3_svc_thunk(void);

uintptr_t bh3_svc_thunk_addr(void) {
  return (uintptr_t)&bh3_svc_thunk;
}

/* Diagnostic & self-healing thunk for libil2cpp.so Monitor::TryEnter (0x5ec8bf8).
 * Saves x1..x18, x29, x30, passes (bad_mon=x0, obj=x19) to bh3_monitor_fix_bogus,
 * and returns the sanitized MonitorData* (or NULL to allocate a fresh one) in x0. */
__asm__(
    ".text\n"
    ".align 4\n"
    ".global bh3_monitor_fix_thunk\n"
    ".type bh3_monitor_fix_thunk, %function\n"
    "bh3_monitor_fix_thunk:\n"
    "  sub  sp, sp, #176\n"
    "  stp  x1,  x2,  [sp, #0]\n"
    "  stp  x3,  x4,  [sp, #16]\n"
    "  stp  x5,  x6,  [sp, #32]\n"
    "  stp  x7,  x8,  [sp, #48]\n"
    "  stp  x9,  x10, [sp, #64]\n"
    "  stp  x11, x12, [sp, #80]\n"
    "  stp  x13, x14, [sp, #96]\n"
    "  stp  x15, x16, [sp, #112]\n"
    "  stp  x17, x18, [sp, #128]\n"
    "  stp  x29, x30, [sp, #144]\n"
    "  add  x29, sp, #144\n"
    "  mov  x1,  x19\n"
    "  bl   bh3_monitor_fix_bogus\n"
    "  ldp  x29, x30, [sp, #144]\n"
    "  ldp  x17, x18, [sp, #128]\n"
    "  ldp  x15, x16, [sp, #112]\n"
    "  ldp  x13, x14, [sp, #96]\n"
    "  ldp  x11, x12, [sp, #80]\n"
    "  ldp  x9,  x10, [sp, #64]\n"
    "  ldp  x7,  x8,  [sp, #48]\n"
    "  ldp  x5,  x6,  [sp, #32]\n"
    "  ldp  x3,  x4,  [sp, #16]\n"
    "  ldp  x1,  x2,  [sp, #0]\n"
    "  add  sp, sp, #176\n"
    "  ret\n"
);

extern void bh3_monitor_fix_thunk(void);

static volatile int g_mon_fix_cnt = 0;

uint64_t bh3_monitor_fix_bogus(uint64_t bad_mon, uint64_t obj) {
  int n = __sync_add_and_fetch(&g_mon_fix_cnt, 1);
  if (n <= 16) {
    uint64_t klass = 0, f16 = 0, f24 = 0;
    if (obj >= 0x10000ULL) {
      const uint64_t *p = (const uint64_t *)(uintptr_t)obj;
      klass = p[0];
      f16   = p[2];
      f24   = p[3];
    }
    hf_log_printf("[mon/FIX] #%d bogus monitor=0x%llx on obj=0x%llx (klass=0x%llx +16=0x%llx +24=0x%llx)\n",
                  n,
                  (unsigned long long)bad_mon,
                  (unsigned long long)obj,
                  (unsigned long long)klass,
                  (unsigned long long)f16,
                  (unsigned long long)f24);
  }
  if (obj >= 0x10000ULL) {
    uint64_t cur = __sync_val_compare_and_swap((volatile uint64_t *)(uintptr_t)(obj + 8), bad_mon, 0ULL);
    if (cur != bad_mon && cur >= 0x10000ULL) {
      return cur;
    }
  }
  return 0ULL;
}

uintptr_t bh3_monitor_fix_thunk_addr(void) {
  return (uintptr_t)&bh3_monitor_fix_thunk;
}

/* 24-byte per-module RX bridge:
 *   mov x16, x30          (preserve caller LR into x16)
 *   ldr x17, [pc, #8]     (load absolute address of bh3_svc_thunk)
 *   br  x17               (tail-jump; thunk's `ret` returns to caller via x30? wait!)
 * Wait: `br x17` keeps x30 == address right after patched `bl bridge`!
 * So thunk saves x30 and returns directly to the instruction after `svc #0`. */
void bh3_svc_emit_module_bridge(uint32_t *cave) {
  uintptr_t thunk = bh3_svc_thunk_addr();
  cave[0] = 0xAA1E03F0u; /* mov x16, x30  (caller_pc = return_addr) */
  cave[1] = 0x58000071u; /* ldr x17, [pc, #12] -> &cave[4] */
  cave[2] = 0xD61F0220u; /* br  x17 */
  cave[3] = 0xD503201Fu; /* nop (align 64-bit literal) */
  memcpy(&cave[4], &thunk, sizeof(thunk));
}

static volatile int g_svc_logs = 0;

int64_t bh3_svc_dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                         uint64_t a3, uint64_t a4, uint64_t a5,
                         uint64_t caller_pc) {
  /* Neutralize inline anti-tamper kill / exit_group traps */
  if (nr == 129 /* SYS_kill */ || nr == 130 /* SYS_tkill */ ||
      nr == 131 /* SYS_tgkill */) {
    int n = __sync_fetch_and_add(&g_svc_logs, 1);
    if (n < 32) {
      hf_log_printf("[svc] BLOCKED kill/tgkill nr=%llu (a0=%llu a1=%llu a2=%llu) ret_pc=0x%llx\n",
                    (unsigned long long)nr, (unsigned long long)a0,
                    (unsigned long long)a1, (unsigned long long)a2,
                    (unsigned long long)caller_pc);
    }
    return 0;
  }
  if (nr == 93 /* SYS_exit */ || nr == 94 /* SYS_exit_group */) {
    int n = __sync_fetch_and_add(&g_svc_logs, 1);
    if (n < 32) {
      hf_log_printf("[svc] BLOCKED exit/exit_group nr=%llu code=%llu ret_pc=0x%llx\n",
                    (unsigned long long)nr, (unsigned long long)a0,
                    (unsigned long long)caller_pc);
    }
    return 0;
  }

  /* Route common Linux ARM64 syscalls through hf_syscall */
  switch (nr) {
    case 24:  /* sched_yield */
    case 122: /* sched_setaffinity */
    case 123: /* sched_getaffinity */
    case 172: /* getpid */
    case 178: /* gettid */
    case 278: /* getrandom */
      return (int64_t)hf_syscall((long)nr, (long)a0, (long)a1, (long)a2,
                                 (long)a3, (long)a4, (long)a5);
    case 113: /* clock_gettime */ {
      struct timespec *ts = (struct timespec *)(uintptr_t)a1;
      if (!ts) return -14; /* -EFAULT */
      clockid_t cid = (a0 == 0) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
      return (clock_gettime(cid, ts) == 0) ? 0 : -errno;
    }
    case 173: /* getppid */
    case 174: /* getuid */
      return 0;
    case 215: /* munmap */
      return (int64_t)hf_munmap((void *)(uintptr_t)a0, (size_t)a1);
    case 222: /* mmap */
      return (int64_t)(uintptr_t)hf_mmap((void *)(uintptr_t)a0, (size_t)a1,
                                         (int)a2, (int)a3, (int)a4, (off_t)a5);
    case 226: /* mprotect */
      return (int64_t)hf_mprotect((void *)(uintptr_t)a0, (size_t)a1, (int)a2);
    case 167: /* prctl */
      return 0;
    default: {
      int n = __sync_fetch_and_add(&g_svc_logs, 1);
      if (n < 48) {
        hf_log_printf("[svc/UNIMPL] nr=%llu a0=0x%llx a1=0x%llx a2=0x%llx ret_pc=0x%llx -> -ENOSYS\n",
                      (unsigned long long)nr, (unsigned long long)a0,
                      (unsigned long long)a1, (unsigned long long)a2,
                      (unsigned long long)caller_pc);
      }
      return -38; /* -ENOSYS */
    }
  }
}
