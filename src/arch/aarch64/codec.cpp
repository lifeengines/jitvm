#include "arch/aarch64/codec.hpp"

#include <string.h>

namespace jitvm {
namespace aarch64 {
namespace {

int64_t sext(uint64_t val, int bits) {
	uint64_t m = 1ULL << (bits - 1);
	return (int64_t)((val ^ m) - m);
}

bool decode_br_reg(uint32_t raw, DecodedInsn* out) {
	// Standard BR / BLR / RET: op0[31:25]=1101011
	if ((raw & 0xFE1FF000u) == 0xD61F0000u) {
		uint32_t opc = (raw >> 21) & 0xF;
		uint32_t op2 = (raw >> 16) & 0x1F;
		uint32_t op3 = (raw >> 10) & 0x3F;
		uint32_t rn = (raw >> 5) & 0x1F;
		uint32_t op4 = raw & 0x1F;
		if (op2 != 0x1F)
			return false;
		// Non-PAC: op3 == 0, op4 == 0, opc in {0(BR), 1(BLR), 2(RET)}
		if (op3 == 0 && op4 == 0 && (opc == 0 || opc == 1 || opc == 2)) {
			out->kind = KIND_BR_REG;
			out->rd = (uint8_t)rn;
			out->is_link = (opc == 1);
			out->br_sub = (opc == 0) ? BR_SUB_BR : (opc == 1 ? BR_SUB_BLR : BR_SUB_RET);
			out->pac = PAC_NONE;
			return true;
		}
		// PAC zero-modifier: BRAAZ(opc=0,op3=2,op4=31)/BRABZ(opc=0,op3=3,op4=31)
		//                    BLRAAZ(opc=1,op3=2,op4=31)/BLRABZ(opc=1,op3=3,op4=31)
		//                    RETAA(opc=2,op3=2,rn=31,op4=31)/RETAB(opc=2,op3=3,rn=31,op4=31)
		if ((op3 == 2 || op3 == 3) && op4 == 0x1F) {
			if (opc == 0 || opc == 1) {
				out->kind = KIND_BR_REG;
				out->rd = (uint8_t)rn;
				out->is_link = (opc == 1);
				out->br_sub = (opc == 0) ? BR_SUB_BR : BR_SUB_BLR;
				out->pac = (op3 == 2) ? PAC_IZA : PAC_IZB;
				return true;
			}
			if (opc == 2 && rn == 0x1F) {
				out->kind = KIND_BR_REG;
				out->rd = 30; // LR
				out->is_link = false;
				out->br_sub = BR_SUB_RET;
				out->pac = (op3 == 2) ? PAC_IA : PAC_IB;
				out->rn = 31; // SP modifier for RETAA/RETAB
				return true;
			}
		}
		// PAC with register/SP modifier: BRAA/BRAB (opc=8), BLRAA/BLRAB (opc=9)
		if ((opc == 8 || opc == 9) && (op3 == 2 || op3 == 3)) {
			out->kind = KIND_BR_REG;
			out->rd = (uint8_t)rn;
			out->rn = (uint8_t)op4; // rm (31 = SP)
			out->is_link = (opc == 9);
			out->br_sub = (opc == 8) ? BR_SUB_BR : BR_SUB_BLR;
			out->pac = (op3 == 2) ? PAC_IA : PAC_IB;
			return true;
		}
	}
	return false;
}

}  // namespace

void decode_insn(uint64_t pc, uint32_t raw, DecodedInsn* out) {
	memset(out, 0, sizeof(*out));
	out->raw = raw;
	out->pc = pc;
	out->kind = KIND_COPY;

	// 1. ADR / ADRP: bit[28:24] == 10000
	if ((raw & 0x1F000000u) == 0x10000000u) {
		out->kind = KIND_ADR;
		out->is_page = (raw >> 31) != 0;
		out->rd = (uint8_t)(raw & 0x1F);
		uint64_t immlo = (raw >> 29) & 0x3;
		uint64_t immhi = (raw >> 5) & 0x7FFFF;
		int64_t imm21 = sext((immhi << 2) | immlo, 21);
		out->imm = out->is_page ? (imm21 << 12) : imm21;
		uint64_t base = out->is_page ? (pc & ~0xFFFULL) : pc;
		out->target = (uint64_t)((int64_t)base + out->imm);
		return;
	}

	// 2. Load register (literal): bit[29:27]=011, bit[25:24]=00 => mask 0x3B000000 == 0x18000000
	if ((raw & 0x3B000000u) == 0x18000000u) {
		uint32_t opc = (raw >> 30) & 0x3;
		bool v = ((raw >> 26) & 1) != 0;
		out->kind = KIND_LDR_LIT;
		out->is_fp = v;
		out->size_code = (uint8_t)opc;
		out->is_prfm = (!v && opc == 3);
		out->rd = (uint8_t)(raw & 0x1F);
		int64_t imm19 = sext((raw >> 5) & 0x7FFFF, 19);
		out->imm = imm19 << 2;
		out->target = (uint64_t)((int64_t)pc + out->imm);
		return;
	}

	// 3. Unconditional branch immediate: B (0x14...) / BL (0x94...)
	if ((raw & 0x7C000000u) == 0x14000000u) {
		out->kind = KIND_B_IMM;
		out->is_link = (raw >> 31) != 0;
		int64_t imm26 = sext(raw & 0x03FFFFFFu, 26);
		out->imm = imm26 << 2;
		out->target = (uint64_t)((int64_t)pc + out->imm);
		return;
	}

	// 4. Conditional branch immediate: B.cond (bit[31:24]=0x54, bit[4]=0)
	if ((raw & 0xFF000010u) == 0x54000000u) {
		out->kind = KIND_B_COND;
		out->cond = (uint8_t)(raw & 0xF);
		int64_t imm19 = sext((raw >> 5) & 0x7FFFF, 19);
		out->imm = imm19 << 2;
		out->target = (uint64_t)((int64_t)pc + out->imm);
		return;
	}

	// 5. CBZ / CBNZ: bit[30:25] == 011010 => mask 0x7E000000 == 0x34000000
	if ((raw & 0x7E000000u) == 0x34000000u) {
		out->kind = KIND_CBZ;
		out->is_64 = (raw >> 31) != 0;
		out->is_nz = ((raw >> 24) & 1) != 0;
		out->rd = (uint8_t)(raw & 0x1F);
		int64_t imm19 = sext((raw >> 5) & 0x7FFFF, 19);
		out->imm = imm19 << 2;
		out->target = (uint64_t)((int64_t)pc + out->imm);
		return;
	}

	// 6. TBZ / TBNZ: bit[30:25] == 011011 => mask 0x7E000000 == 0x36000000
	if ((raw & 0x7E000000u) == 0x36000000u) {
		out->kind = KIND_TBZ;
		out->is_64 = (raw >> 31) != 0;
		out->is_nz = ((raw >> 24) & 1) != 0;
		out->bit_pos = (uint8_t)(((raw >> 31) << 5) | ((raw >> 19) & 0x1F));
		out->rd = (uint8_t)(raw & 0x1F);
		int64_t imm14 = sext((raw >> 5) & 0x3FFF, 14);
		out->imm = imm14 << 2;
		out->target = (uint64_t)((int64_t)pc + out->imm);
		return;
	}

	// 7. Unconditional branch register: BR / BLR / RET (+ PAC variants)
	if (decode_br_reg(raw, out))
		return;

	// 8. Exclusive load/store (LL/SC):
	//    bit[29:24]=001000, bit[23]=0 (o2=0, distinguishes from LDAR/STLR/CAS where bit[23]=1),
	//    bit[22]=L (1=load, 0=store). Mask = 0x3FC00000.
	if ((raw & 0x3FC00000u) == 0x08400000u) {
		out->kind = KIND_EXCL_LOAD;
		return;
	}
	if ((raw & 0x3FC00000u) == 0x08000000u) {
		out->kind = KIND_EXCL_STORE;
		return;
	}

	// 9. Trap: BRK #imm16 (0xD4200000) / HLT #imm16 (0xD4400000)
	if ((raw & 0xFFE0001Fu) == 0xD4200000u || (raw & 0xFFE0001Fu) == 0xD4400000u) {
		out->kind = KIND_TRAP;
		out->imm = (int64_t)((raw >> 5) & 0xFFFF);
		return;
	}

	// 10. Supervisor call: SVC #imm16 (0xD4000001)
	if ((raw & 0xFFE0001Fu) == 0xD4000001u) {
		out->kind = KIND_SVC;
		out->imm = (int64_t)((raw >> 5) & 0xFFFF);
		return;
	}
}

bool A64Buf::emit32(uint32_t insn) {
	if (!p || (size_t)(end - p) < 4) {
		p = nullptr;
		return false;
	}
	memcpy(p, &insn, 4);
	p += 4;
	return true;
}

bool A64Buf::emit_u64(uint64_t v) {
	if (!p || (size_t)(end - p) < 8) {
		p = nullptr;
		return false;
	}
	memcpy(p, &v, 8);
	p += 8;
	return true;
}

bool A64Buf::emit_ldr_lit_u64(uint8_t rt, uint64_t value) {
	if (!p || lit_count >= (int)(sizeof(lits) / sizeof(lits[0]))) {
		p = nullptr;
		return false;
	}
	uint8_t* at = p;
	if (!emit32(enc_ldr_lit64(rt, 0)))
		return false;
	lits[lit_count].insn_at = at;
	lits[lit_count].rt = rt;
	lits[lit_count].value = value;
	lit_count++;
	return true;
}

bool A64Buf::flush_literals() {
	if (!p)
		return false;
	if (lit_count == 0)
		return true;
	if (((uintptr_t)p & 7u) != 0) {
		if (!emit32(enc_nop()))
			return false;
	}
	for (int i = 0; i < lit_count; i++) {
		uint8_t* slot = p;
		if (!emit_u64(lits[i].value))
			return false;
		int64_t diff = (int64_t)((intptr_t)slot - (intptr_t)lits[i].insn_at);
		if (diff < -(1 << 20) || diff >= (1 << 20) || (diff & 3) != 0) {
			p = nullptr;
			return false;
		}
		uint32_t patched = enc_ldr_lit64(lits[i].rt, (int32_t)diff);
		memcpy(lits[i].insn_at, &patched, 4);
	}
	lit_count = 0;
	return true;
}

bool can_branch26(uintptr_t from, uintptr_t to) {
	int64_t diff = (int64_t)to - (int64_t)from;
	if ((diff & 3) != 0)
		return false;
	return diff >= -0x08000000LL && diff <= 0x07FFFFFCLL;
}

bool patch_b_at(uint8_t* insn_at, uintptr_t target) {
	if (!insn_at || !can_branch26((uintptr_t)insn_at, target))
		return false;
	int32_t diff = (int32_t)((int64_t)target - (int64_t)(uintptr_t)insn_at);
	uint32_t old_insn = 0;
	memcpy(&old_insn, insn_at, 4);
	uint32_t new_insn = (old_insn & 0xFC000000u) | (uint32_t)((diff >> 2) & 0x03FFFFFF);
	memcpy(insn_at, &new_insn, 4);
	return true;
}

bool patch_cond_branch_at(uint8_t* insn_at, uintptr_t target) {
	if (!insn_at)
		return false;
	int64_t diff = (int64_t)target - (int64_t)(uintptr_t)insn_at;
	if ((diff & 3) != 0)
		return false;
	uint32_t old_insn = 0;
	memcpy(&old_insn, insn_at, 4);
	if ((old_insn & 0x7E000000u) == 0x36000000u) {
		// TBZ / TBNZ: 14-bit signed word offset at bits[18:5]
		if (diff < -0x8000 || diff > 0x7FFC)
			return false;
		uint32_t imm14 = (uint32_t)((diff >> 2) & 0x3FFF);
		uint32_t patched = (old_insn & ~(0x3FFFu << 5)) | (imm14 << 5);
		memcpy(insn_at, &patched, 4);
		return true;
	}
	// B.cond / CBZ / CBNZ: 19-bit signed word offset at bits[23:5]
	if (diff < -0x100000 || diff > 0xFFFFC)
		return false;
	uint32_t imm19 = (uint32_t)((diff >> 2) & 0x7FFFF);
	uint32_t patched = (old_insn & ~(0x7FFFFu << 5)) | (imm19 << 5);
	memcpy(insn_at, &patched, 4);
	return true;
}

bool emit_mov_imm64(A64Buf& buf, uint8_t rd, uint64_t val) {
	if (!buf.emit32(enc_movz64(rd, (uint16_t)(val & 0xFFFFu), 0)))
		return false;
	for (uint8_t s = 1; s < 4; s++) {
		uint16_t part = (uint16_t)((val >> (s * 16)) & 0xFFFFu);
		if (part != 0) {
			if (!buf.emit32(enc_movk64(rd, part, s)))
				return false;
		}
	}
	return true;
}

}  // namespace aarch64
}  // namespace jitvm
