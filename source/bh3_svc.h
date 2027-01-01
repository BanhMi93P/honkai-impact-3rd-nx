#ifndef BH3_SVC_H
#define BH3_SVC_H

#include <stdint.h>

/* Returns 64-bit Linux ARM64 syscall result (negative -errno on error). */
int64_t bh3_svc_dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                         uint64_t a3, uint64_t a4, uint64_t a5,
                         uint64_t caller_pc);

/* Address of the assembly entry thunk invoked by per-module svc #0 caves. */
uintptr_t bh3_svc_thunk_addr(void);

/* Writes a position-independent 20-byte bridge inside `cave` (RX page within
 * +-128 MB of the module's svc #0 sites) and flushes nothing (done before RX map). */
void bh3_svc_emit_module_bridge(uint32_t *cave);

/* Address of the assembly thunk invoked by libil2cpp.so Monitor::TryEnter guard. */
uintptr_t bh3_monitor_fix_thunk_addr(void);

#endif /* BH3_SVC_H */
