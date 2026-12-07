#include "arch/aarch64/internal.hpp"
#include "arch/aarch64/cache.hpp"

#include "platform/memory.hpp"

#include <string.h>

namespace jitvm {
namespace aarch64 {
namespace {

bool emit_b_to(A64Buf& buf, uintptr_t target) {
	if (!can_branch26((uintptr_t)buf.p, target))
		return false;
	uint8_t* at = buf.p;
	if (!buf.emit32(enc_b(0)))
		return false;
	return patch_b_at(at, target);
}

// Emit standard stub prologue:
//   bti jc
//   ldr x16, [x18, #CTX_TMP0]
bool emit_stub_prologue(A64Buf& buf) {
	return buf.emit32(enc_bti_jc()) &&
		buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0));
}

bool emit_finish_flow(A64Buf& buf, bool save_x16, jitvm_flow flow_type, uint64_t flow_ip) {
	if (save_x16 && !buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0)))
		return false;
	if (flow_enabled()) {
		if (!emit_mov_imm64(buf, 16, (uint64_t)flow_type))
			return false;
		if (!buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_FLOWTYPE)))
			return false;
		if (!buf.emit_ldr_lit_u64(16, flow_ip))
			return false;
		if (!buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_FLOWIP)))
			return false;
	}
	return emit_b_to(buf, dispatch_target(flow_enabled()));
}

uintptr_t install_stub(uintptr_t guest_pc, A64Buf& buf) {
	if (!buf.ok() || !buf.flush_literals()) {
		abandon_code(buf);
		mark_translate_fault(guest_pc, 1);
		return error_proc();
	}
	finish_code(buf);
	uintptr_t stub = (uintptr_t)buf.start;
	if (!cache_insert(guest_pc, stub)) {
		mark_translate_fault(guest_pc, 2);
		return error_proc();
	}
	return stub;
}

uintptr_t emit_copy(const DecodedInsn& d) {
	A64Buf buf = begin_code(16);
	if (!buf.ok())
		return error_proc();
	emit_stub_prologue(buf);
	buf.emit32(d.raw);
	emit_b_to(buf, tail4_proc());
	return install_stub(d.pc, buf);
}

uintptr_t emit_adr(const DecodedInsn& d) {
	if (d.rd == 31) {
		A64Buf buf = begin_code(16);
		if (!buf.ok())
			return error_proc();
		emit_stub_prologue(buf);
		buf.emit32(enc_nop());
		emit_b_to(buf, tail4_proc());
		return install_stub(d.pc, buf);
	}
	A64Buf buf = begin_code(48);
	if (!buf.ok())
		return error_proc();
	emit_stub_prologue(buf);
	buf.emit_ldr_lit_u64(d.rd, d.target);
	// If rd == 16, x16 was overwritten by the guest instruction; save it before tail4.
	emit_b_to(buf, (d.rd == 16) ? tail4_proc() : tail4_x16_saved_proc());
	return install_stub(d.pc, buf);
}

uint32_t encode_ldr_zero_x16(const DecodedInsn& d) {
	uint32_t rt = (uint32_t)(d.rd & 31);
	if (!d.is_fp) {
		switch (d.size_code) {
		case 0: return 0xB9400200u | rt; // LDR Wt, [x16]
		case 1: return 0xF9400200u | rt; // LDR Xt, [x16]
		case 2: return 0xB9800200u | rt; // LDRSW Xt, [x16]
		default: return enc_nop();
		}
	}
	switch (d.size_code) {
	case 0: return 0xBD400200u | rt; // LDR St, [x16]
	case 1: return 0xFD400200u | rt; // LDR Dt, [x16]
	case 2: return 0x3DC00200u | rt; // LDR Qt, [x16]
	default: return enc_nop();
	}
}

uintptr_t emit_ldr_lit(const DecodedInsn& d) {
	if (d.is_prfm || (d.is_fp && d.size_code == 3)) {
		A64Buf buf = begin_code(16);
		if (!buf.ok())
			return error_proc();
		emit_stub_prologue(buf);
		buf.emit32(enc_nop());
		emit_b_to(buf, tail4_proc());
		return install_stub(d.pc, buf);
	}
	A64Buf buf = begin_code(48);
	if (!buf.ok())
		return error_proc();
	// Note: guest x16 is already in [x18, #CTX_TMP0].
	// We only need to restore x16 from CTX_TMP0 if we don't clobber it, or save it after if rd==16 (GPR).
	buf.emit32(enc_bti_jc());
	buf.emit_ldr_lit_u64(16, d.target);
	buf.emit32(encode_ldr_zero_x16(d));
	bool wrote_x16 = (!d.is_fp && d.rd == 16);
	emit_b_to(buf, wrote_x16 ? tail4_proc() : tail4_x16_saved_proc());
	return install_stub(d.pc, buf);
}

uintptr_t emit_b_imm(const DecodedInsn& d) {
	A64Buf buf = begin_code(96);
	if (!buf.ok())
		return error_proc();
	emit_stub_prologue(buf);
	if (d.is_link)
		buf.emit_ldr_lit_u64(30, d.pc + 4);
	buf.emit_ldr_lit_u64(16, d.target);
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	if (!flow_enabled()) {
		uintptr_t cached = cache_lookup(d.target);
		if (cached && can_branch26((uintptr_t)buf.p, cached)) {
			// Direct chaining when target stub already exists; restore guest x16 first.
			buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0));
			emit_b_to(buf, cached);
			return install_stub(d.pc, buf);
		}
	}
	emit_finish_flow(buf, false, d.is_link ? JITVM_FLOW_CALL_IMM : JITVM_FLOW_JUMP_IMM, d.pc);
	return install_stub(d.pc, buf);
}

uintptr_t emit_cond_branch(const DecodedInsn& d) {
	A64Buf buf = begin_code(160);
	if (!buf.ok())
		return error_proc();
	emit_stub_prologue(buf);

	// Re-emit original conditional branch with offset patched to L_taken.
	// Note: B.cond / CBZ / CBNZ / TBZ / TBNZ do not modify NZCV, and x16 is already restored.
	uint8_t* cond_at = buf.p;
	if (d.kind == KIND_B_COND)
		buf.emit32(enc_b_cond(d.cond, 0));
	else if (d.kind == KIND_CBZ)
		buf.emit32(enc_cbz_cbnz(d.is_64, d.is_nz, d.rd, 0));
	else
		buf.emit32(enc_tbz_tbnz(d.is_nz, d.bit_pos, d.rd, 0));

	// Fallthrough path: ctx->pc = d.pc + 4
	buf.emit_ldr_lit_u64(16, d.pc + 4);
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	emit_finish_flow(buf, false, JITVM_FLOW_COND, d.pc);

	// L_taken path: ctx->pc = d.target
	uintptr_t taken_at = (uintptr_t)buf.p;
	if (!patch_cond_branch_at(cond_at, taken_at)) {
		abandon_code(buf);
		return error_proc();
	}
	buf.emit_ldr_lit_u64(16, d.target);
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	emit_finish_flow(buf, false, JITVM_FLOW_COND, d.pc);

	return install_stub(d.pc, buf);
}

bool emit_aut_x16(A64Buf& buf, PacMode pac, uint8_t modifier_reg) {
	switch (pac) {
	case PAC_NONE:
		return true;
	case PAC_IA:
		if (modifier_reg == 31)
			return buf.emit32(enc_autia_sp(16));
		return buf.emit32(enc_autia(16, modifier_reg));
	case PAC_IB:
		if (modifier_reg == 31)
			return buf.emit32(enc_autib_sp(16));
		return buf.emit32(enc_autib(16, modifier_reg));
	case PAC_IZA:
		return buf.emit32(enc_autiza(16));
	case PAC_IZB:
		return buf.emit32(enc_autizb(16));
	}
	return false;
}

uintptr_t emit_br_reg(const DecodedInsn& d) {
	A64Buf buf = begin_code(128);
	if (!buf.ok())
		return error_proc();
	buf.emit32(enc_bti_jc());

	// Step 1: Load target register into x16 without clobbering it first.
	if (d.rd == 16) {
		buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0));
	} else if (d.rd == 31) {
		buf.emit32(enc_mov_reg(16, 31)); // XZR -> 0 (wait: MOV X16, XZR = ORR X16, XZR, XZR)
	} else {
		buf.emit32(enc_mov_reg(16, d.rd));
	}

	// Step 2: If PAC branch, authenticate x16 in place.
	// Note: if modifier register is x16 (rare, e.g. BRAA Xn, X16), restore x16 first?
	// If d.rn == 16 and d.pac is IA/IB, load modifier via x17? Usually modifier is SP or Xn!=16.
	if (d.pac != PAC_NONE) {
		if ((d.pac == PAC_IA || d.pac == PAC_IB) && d.rn == 16) {
			// Save target in ctx->pc temporarily, load guest x16 into x17, auth, restore x17.
			buf.emit32(enc_str_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
			buf.emit32(enc_ldr_uimm64(17, A64_CTX_REG, CTX_OFF_TMP0));
			emit_aut_x16(buf, d.pac, 17);
			buf.emit32(enc_ldr_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
		} else {
			emit_aut_x16(buf, d.pac, d.rn);
		}
	}

	// Step 3: Store target into ctx->pc BEFORE overwriting X30 (critical for BLR X30!).
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));

	// Step 4: If BLR*, write return address (guest_pc + 4) into LR (X30).
	if (d.is_link)
		buf.emit_ldr_lit_u64(30, d.pc + 4);

	jitvm_flow ftype = JITVM_FLOW_JUMP_REG;
	if (d.br_sub == BR_SUB_BLR)
		ftype = JITVM_FLOW_CALL_REG;
	else if (d.br_sub == BR_SUB_RET)
		ftype = JITVM_FLOW_RETURN;

	emit_finish_flow(buf, false, ftype, d.pc);
	return install_stub(d.pc, buf);
}

uintptr_t emit_trap(const DecodedInsn& d) {
	A64Buf buf = begin_code(48);
	if (!buf.ok())
		return error_proc();
	buf.emit32(enc_bti_jc());
	buf.emit_ldr_lit_u64(16, d.pc);
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	emit_b_to(buf, exit_callback_proc());
	return install_stub(d.pc, buf);
}

uintptr_t emit_svc(const DecodedInsn& d) {
	A64Buf buf = begin_code(24);
	if (!buf.ok())
		return error_proc();
	emit_stub_prologue(buf);
	buf.emit32(d.raw);
	emit_b_to(buf, tail4_proc());
	return install_stub(d.pc, buf);
}

// LL/SC atomic microblock translation (LDXR*/LDAXR*/LDXP*/LDAXP* ... STXR*/STLXR*/STXP*/STLXP*).
// Keeps the entire exclusive sequence (and optional retry branch back to LDXR) in contiguous native
// code with ZERO hooks, cache lookups, or non-stack memory accesses in between so the hardware
// Exclusive Monitor is never cleared.
uintptr_t emit_excl_microblock(const DecodedInsn& first) {
	constexpr int kMaxInsns = 16;
	DecodedInsn seq[kMaxInsns];
	seq[0] = first;

	int count = 1;
	int store_idx = -1;
	for (int i = 1; i < kMaxInsns; i++) {
		uint64_t npc = first.pc + (uint64_t)i * 4ULL;
		uint32_t raw = *(const uint32_t*)(uintptr_t)npc;
		decode_insn(npc, raw, &seq[i]);
		count = i + 1;

		if (seq[i].kind == KIND_EXCL_STORE) {
			store_idx = i;
			// Include one optional trailing conditional retry branch (e.g. CBNZ Ws, ldxr_pc)
			// if it follows immediately and targets first.pc.
			if (i + 1 < kMaxInsns) {
				uint64_t bpc = npc + 4;
				uint32_t braw = *(const uint32_t*)(uintptr_t)bpc;
				DecodedInsn bdec;
				decode_insn(bpc, braw, &bdec);
				if ((bdec.kind == KIND_B_COND || bdec.kind == KIND_CBZ || bdec.kind == KIND_TBZ) &&
					bdec.target == first.pc) {
					seq[i + 1] = bdec;
					count = i + 2;
				}
			}
			break;
		}

		// Abort microblock if unsafe control-flow/PC-relative/trap/svc appears mid-sequence.
		if (seq[i].kind == KIND_B_IMM || seq[i].kind == KIND_BR_REG ||
			seq[i].kind == KIND_TRAP || seq[i].kind == KIND_SVC ||
			seq[i].kind == KIND_ADR || seq[i].kind == KIND_LDR_LIT ||
			seq[i].kind == KIND_EXCL_LOAD) {
			store_idx = -1;
			break;
		}
	}

	if (store_idx < 0)
		return emit_copy(first);

	struct ExitEdge {
		uint8_t* cond_at;
		uint64_t target;
	};
	ExitEdge exits[kMaxInsns];
	int exit_count = 0;

	A64Buf buf = begin_code(512);
	if (!buf.ok())
		return error_proc();

	emit_stub_prologue(buf);
	uintptr_t loop_top = (uintptr_t)buf.p;

	for (int i = 0; i < count; i++) {
		const DecodedInsn& d = seq[i];
		if (d.kind == KIND_B_COND || d.kind == KIND_CBZ || d.kind == KIND_TBZ) {
			uint8_t* cat = buf.p;
			uint32_t insn = 0;
			if (d.kind == KIND_B_COND)
				insn = enc_b_cond(d.cond, 0);
			else if (d.kind == KIND_CBZ)
				insn = enc_cbz_cbnz(d.is_64, d.is_nz, d.rd, 0);
			else
				insn = enc_tbz_tbnz(d.is_nz, d.bit_pos, d.rd, 0);
			buf.emit32(insn);

			if (d.target == first.pc) {
				// Retry branch back to LDXR inside this microblock: patch directly to loop_top.
				if (!patch_cond_branch_at(cat, loop_top)) {
					abandon_code(buf);
					return emit_copy(first);
				}
			} else if (d.target > d.pc && d.target <= seq[count - 1].pc &&
				((d.target - first.pc) & 3u) == 0) {
				// Forward branch within the microblock? Defer to external exit edge for simplicity & exact PC.
				exits[exit_count].cond_at = cat;
				exits[exit_count].target = d.target;
				exit_count++;
			} else {
				exits[exit_count].cond_at = cat;
				exits[exit_count].target = d.target;
				exit_count++;
			}
		} else {
			buf.emit32(d.raw);
		}
	}

	// Normal fallthrough past end of microblock: advance ctx->pc to seq[count - 1].pc + 4.
	uint64_t end_pc = seq[count - 1].pc + 4;
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0));
	buf.emit_ldr_lit_u64(16, end_pc);
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	emit_b_to(buf, dispatch_target(false));

	// Early conditional exit edges (e.g., compare-exchange mismatch branch skipping STXR).
	for (int e = 0; e < exit_count; e++) {
		uintptr_t edge_at = (uintptr_t)buf.p;
		if (!patch_cond_branch_at(exits[e].cond_at, edge_at)) {
			abandon_code(buf);
			return emit_copy(first);
		}
		buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0));
		buf.emit_ldr_lit_u64(16, exits[e].target);
		buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
		emit_b_to(buf, dispatch_target(false));
	}

	return install_stub(first.pc, buf);
}

}  // namespace

uintptr_t translate_insn(uintptr_t guest_pc) {
	if (!guest_pc || (guest_pc & 3u) != 0) {
		mark_translate_fault(guest_pc, 3);
		return error_proc();
	}
	uint32_t raw = *(const uint32_t*)guest_pc;
	DecodedInsn d;
	decode_insn((uint64_t)guest_pc, raw, &d);

	switch (d.kind) {
	case KIND_COPY:
	case KIND_EXCL_STORE:
		return emit_copy(d);
	case KIND_ADR:
		return emit_adr(d);
	case KIND_LDR_LIT:
		return emit_ldr_lit(d);
	case KIND_B_IMM:
		return emit_b_imm(d);
	case KIND_B_COND:
	case KIND_CBZ:
	case KIND_TBZ:
		return emit_cond_branch(d);
	case KIND_BR_REG:
		return emit_br_reg(d);
	case KIND_EXCL_LOAD:
		return emit_excl_microblock(d);
	case KIND_TRAP:
		return emit_trap(d);
	case KIND_SVC:
		return emit_svc(d);
	}
	return error_proc();
}

}  // namespace aarch64
}  // namespace jitvm
