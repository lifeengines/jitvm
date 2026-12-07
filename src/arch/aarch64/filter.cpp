#include "arch/aarch64/internal.hpp"
#include "arch/backend.h"

#include "platform/lock.hpp"
#include "platform/memory.hpp"

#include <jitvm/jitvm_aarch64.h>

#include <string.h>

namespace jitvm {
namespace aarch64 {
namespace {

struct FilterCode {
	uint8_t* proc;
	uint32_t size;
	uint32_t start_off;
	uint32_t end_off;
	uint32_t match_off;
	uint32_t unmatch_off;
};

FilterCode* emit_filter(uintptr_t start, uintptr_t end, int outside, uintptr_t match, uintptr_t unmatch) {
	A64Buf buf = begin_code(192);
	if (!buf.ok())
		return nullptr;

	FilterCode local;
	memset(&local, 0, sizeof(local));
	local.proc = buf.start;

	// Entry invariant: x18 = ThreadCtx*, guest x16 saved in [x18, #CTX_TMP0].
	// Preserve guest x17 and NZCV across range check.
	buf.emit32(enc_bti_jc());
	buf.emit32(enc_str_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
	buf.emit32(enc_mrs_nzcv(17));
	buf.emit32(enc_str_uimm64(17, A64_CTX_REG, CTX_OFF_TMP2));

	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	buf.emit_ldr_lit_u64(17, (uint64_t)start);
	buf.emit32(enc_cmp_reg(16, 17));
	// cond 3 = LO (unsigned <), cond 2 = HS (unsigned >=)
	uint8_t* j1 = buf.p;
	buf.emit32(enc_b_cond(3, 0)); // b.lo L_out1

	buf.emit_ldr_lit_u64(17, (uint64_t)end);
	buf.emit32(enc_cmp_reg(16, 17));
	uint8_t* j2 = buf.p;
	buf.emit32(enc_b_cond(2, 0)); // b.hs L_out2

	uint8_t* lit_match_insn = nullptr;
	uint8_t* lit_unmatch_insn = nullptr;

	if (!outside) {
		// Inside [start, end): match! Set JITVM_FLAG_MATCH (bit 1).
		buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_FLAGS));
		buf.emit32(enc_orr_x_imm2(16, 16));
		buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_FLAGS));
		lit_match_insn = buf.p;
		buf.emit_ldr_lit_u64(16, (uint64_t)match);
		uint8_t* b_join = buf.p;
		buf.emit32(enc_b(0));

		uintptr_t unmatch_at = (uintptr_t)buf.p;
		patch_cond_branch_at(j1, unmatch_at);
		patch_cond_branch_at(j2, unmatch_at);
		lit_unmatch_insn = buf.p;
		buf.emit_ldr_lit_u64(16, (uint64_t)unmatch);

		patch_b_at(b_join, (uintptr_t)buf.p);
	} else {
		// Inside [start, end): unmatch!
		lit_unmatch_insn = buf.p;
		buf.emit_ldr_lit_u64(16, (uint64_t)unmatch);
		uint8_t* b_join = buf.p;
		buf.emit32(enc_b(0));

		uintptr_t match_at = (uintptr_t)buf.p;
		patch_cond_branch_at(j1, match_at);
		patch_cond_branch_at(j2, match_at);
		buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_FLAGS));
		buf.emit32(enc_orr_x_imm2(16, 16));
		buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_FLAGS));
		lit_match_insn = buf.p;
		buf.emit_ldr_lit_u64(16, (uint64_t)match);

		patch_b_at(b_join, (uintptr_t)buf.p);
	}

	// Restore NZCV, x17, and branch to selected target in x16.
	buf.emit32(enc_ldr_uimm64(17, A64_CTX_REG, CTX_OFF_TMP2));
	buf.emit32(enc_msr_nzcv(17));
	buf.emit32(enc_ldr_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
	buf.emit32(enc_br(16));

	// Flush literals manually to capture exact byte offsets of start, end, match, unmatch.
	if (((uintptr_t)buf.p & 7u) != 0)
		buf.emit32(enc_nop());
	if (!buf.ok()) {
		abandon_code(buf);
		return nullptr;
	}

	for (int i = 0; i < buf.lit_count; i++) {
		uint8_t* slot = buf.p;
		uint32_t off = (uint32_t)(slot - buf.start);
		if (buf.lits[i].insn_at == lit_match_insn)
			local.match_off = off;
		else if (buf.lits[i].insn_at == lit_unmatch_insn)
			local.unmatch_off = off;
		else if (i == 0)
			local.start_off = off;
		else if (i == 1)
			local.end_off = off;

		if (!buf.emit_u64(buf.lits[i].value)) {
			abandon_code(buf);
			return nullptr;
		}
		int64_t diff = (int64_t)((intptr_t)slot - (intptr_t)buf.lits[i].insn_at);
		uint32_t patched = enc_ldr_lit64(buf.lits[i].rt, (int32_t)diff);
		memcpy(buf.lits[i].insn_at, &patched, 4);
	}
	buf.lit_count = 0;

	local.size = (uint32_t)buf.used();
	finish_code(buf);

	FilterCode* out = (FilterCode*)mem_alloc(sizeof(FilterCode));
	if (!out)
		return nullptr;
	*out = local;
	return out;
}

}  // namespace
}  // namespace aarch64
}  // namespace jitvm

struct jitvm_aarch64_range_filter {
	jitvm::aarch64::FilterCode* code;
	uintptr_t start;
	uintptr_t end;
};

extern "C" jitvm_aarch64_range_filter* jitvm_aarch64_range_filter_create(uintptr_t start, uintptr_t end, int outside) {
	jitvm::LockGuard guard(jitvm::code_lock());
	uintptr_t match = jitvm::active_backend()->default_filter();
	uintptr_t unmatch = match;
	auto* code = jitvm::aarch64::emit_filter(start, end, outside, match, unmatch);
	if (!code)
		return nullptr;
	auto* filter = (jitvm_aarch64_range_filter*)jitvm::mem_alloc(sizeof(jitvm_aarch64_range_filter));
	if (!filter) {
		jitvm::mem_free(code);
		return nullptr;
	}
	filter->code = code;
	filter->start = start;
	filter->end = end;
	return filter;
}

extern "C" void jitvm_aarch64_range_filter_destroy(jitvm_aarch64_range_filter* filter) {
	if (!filter)
		return;
	jitvm::mem_free(filter->code);
	jitvm::mem_free(filter);
}

extern "C" uintptr_t jitvm_aarch64_range_filter_proc(const jitvm_aarch64_range_filter* filter) {
	if (!filter || !filter->code)
		return 0;
	return (uintptr_t)filter->code->proc;
}

extern "C" void jitvm_aarch64_range_filter_set_range(jitvm_aarch64_range_filter* filter, uintptr_t start, uintptr_t end) {
	if (!filter || !filter->code)
		return;
	filter->start = start;
	filter->end = end;
	uint64_t s = (uint64_t)start;
	uint64_t e = (uint64_t)end;
	memcpy(filter->code->proc + filter->code->start_off, &s, sizeof(s));
	memcpy(filter->code->proc + filter->code->end_off, &e, sizeof(e));
	jitvm::code_flush(filter->code->proc, filter->code->size);
}

extern "C" void jitvm_aarch64_range_filter_set_targets(jitvm_aarch64_range_filter* filter, uintptr_t match, uintptr_t unmatch) {
	if (!filter || !filter->code)
		return;
	uint64_t m = (uint64_t)match;
	uint64_t u = (uint64_t)unmatch;
	memcpy(filter->code->proc + filter->code->match_off, &m, sizeof(m));
	memcpy(filter->code->proc + filter->code->unmatch_off, &u, sizeof(u));
	jitvm::code_flush(filter->code->proc, filter->code->size);
}

extern "C" uintptr_t jitvm_aarch64_range_filter_start(const jitvm_aarch64_range_filter* filter) {
	return filter ? filter->start : 0;
}

extern "C" uintptr_t jitvm_aarch64_range_filter_end(const jitvm_aarch64_range_filter* filter) {
	return filter ? filter->end : 0;
}
