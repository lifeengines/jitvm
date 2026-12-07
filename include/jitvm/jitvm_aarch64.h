#ifndef JITVM_JITVM_AARCH64_H
#define JITVM_JITVM_AARCH64_H

#include "jitvm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct jitvm_regs_aarch64 {
	uint64_t x[31];      // x0..x30 (x29=fp, x30=lr)
	uint64_t sp;         // guest stack pointer
	uint64_t pc;         // current/next guest instruction address
	uint64_t pstate;     // NZCV condition flags (bits[31:28])
	uint32_t last_error; // host errno captured before callback, restored on return
	uint32_t reserved;
} jitvm_regs_aarch64;

void* jitvm_aarch64_translated_proc(uintptr_t guest_pc);
uint32_t jitvm_aarch64_last_fault(uintptr_t* ip, uint32_t* blocks, uint32_t* used, uint32_t* reserved);
void jitvm_aarch64_code_stats(uint32_t* blocks, uint32_t* used, uint32_t* reserved);

typedef struct jitvm_aarch64_range_filter jitvm_aarch64_range_filter;

jitvm_aarch64_range_filter* jitvm_aarch64_range_filter_create(uintptr_t start, uintptr_t end, int outside);
void jitvm_aarch64_range_filter_destroy(jitvm_aarch64_range_filter* filter);
uintptr_t jitvm_aarch64_range_filter_proc(const jitvm_aarch64_range_filter* filter);
void jitvm_aarch64_range_filter_set_range(jitvm_aarch64_range_filter* filter, uintptr_t start, uintptr_t end);
void jitvm_aarch64_range_filter_set_targets(jitvm_aarch64_range_filter* filter, uintptr_t match, uintptr_t unmatch);
uintptr_t jitvm_aarch64_range_filter_start(const jitvm_aarch64_range_filter* filter);
uintptr_t jitvm_aarch64_range_filter_end(const jitvm_aarch64_range_filter* filter);

#ifdef __cplusplus
}
#endif

#endif
