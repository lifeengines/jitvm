#ifndef JITVM_AARCH64_CODEC_HPP
#define JITVM_AARCH64_CODEC_HPP

#include <stddef.h>
#include <stdint.h>

namespace jitvm {
namespace aarch64 {

enum InsnKind {
	KIND_COPY = 0,
	KIND_ADR,        // ADR / ADRP
	KIND_LDR_LIT,    // LDR (literal) GPR/SIMD, LDRSW (literal), PRFM (literal)
	KIND_B_IMM,      // B / BL
	KIND_B_COND,     // B.cond
	KIND_CBZ,        // CBZ / CBNZ
	KIND_TBZ,        // TBZ / TBNZ
	KIND_BR_REG,     // BR / BLR / RET (+ PAC BRAA/BRAB/BRAAZ/BRABZ/BLRAA/BLRAB/BLRAAZ/BLRABZ/RETAA/RETAB)
	KIND_EXCL_LOAD,  // LDXR / LDAXR / LDXP / LDAXP (+ B/H)
	KIND_EXCL_STORE, // STXR / STLXR / STXP / STLXP (+ B/H)
	KIND_TRAP,       // BRK / HLT
	KIND_SVC         // SVC
};

enum BranchRegSubkind {
	BR_SUB_BR = 0,
	BR_SUB_BLR = 1,
	BR_SUB_RET = 2
};

enum PacMode {
	PAC_NONE = 0,
	PAC_IA,   // key A, modifier Xm (or SP when rm == 31)
	PAC_IB,   // key B, modifier Xm (or SP when rm == 31)
	PAC_IZA,  // key A, zero modifier
	PAC_IZB   // key B, zero modifier
};

struct DecodedInsn {
	uint32_t raw;
	uint64_t pc;
	InsnKind kind;
	uint8_t rd;          // primary destination/target register (0..31)
	uint8_t rn;          // secondary register (base / PAC modifier)
	uint8_t cond;        // B.cond condition code (0..15)
	uint8_t size_code;   // LDR literal opc / access size selector
	bool is_link;        // BL / BLR / BLRAA*
	bool is_page;        // ADRP
	bool is_fp;          // LDR (literal) SIMD&FP
	bool is_prfm;        // PRFM (literal)
	bool is_64;          // CBZ/CBNZ/TBZ sf
	bool is_nz;          // CBNZ/TBNZ
	uint8_t bit_pos;     // TBZ/TBNZ bit index (0..63)
	BranchRegSubkind br_sub;
	PacMode pac;
	int64_t imm;
	uint64_t target;     // resolved PC-relative target address
};

void decode_insn(uint64_t pc, uint32_t raw, DecodedInsn* out);

struct LitFixup {
	uint8_t* insn_at;
	uint8_t rt;
	uint64_t value;
};

struct A64Buf {
	uint8_t* start;
	uint8_t* p;
	uint8_t* end;
	LitFixup lits[32];
	int lit_count;

	bool ok() const { return p != nullptr && p <= end; }
	size_t used() const { return start ? (size_t)(p - start) : 0; }
	size_t avail() const { return (p && end >= p) ? (size_t)(end - p) : 0; }

	bool emit32(uint32_t insn);
	bool emit_u64(uint64_t v);
	bool emit_ldr_lit_u64(uint8_t rt, uint64_t value);
	bool flush_literals();
};

// Encoding primitives
inline uint32_t enc_nop() { return 0xD503201Fu; }
inline uint32_t enc_bti_jc() { return 0xD50324DFu; }
inline uint32_t enc_brk(uint16_t imm16) { return 0xD4200000u | ((uint32_t)imm16 << 5); }
inline uint32_t enc_mov_reg(uint8_t rd, uint8_t rn) {
	return 0xAA0003E0u | ((uint32_t)(rn & 31) << 16) | (uint32_t)(rd & 31);
}
inline uint32_t enc_ldr_uimm64(uint8_t rt, uint8_t rn, uint32_t byte_off) {
	uint32_t imm12 = (byte_off >> 3) & 0xFFFu;
	return 0xF9400000u | (imm12 << 10) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_str_uimm64(uint8_t rt, uint8_t rn, uint32_t byte_off) {
	uint32_t imm12 = (byte_off >> 3) & 0xFFFu;
	return 0xF9000000u | (imm12 << 10) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_ldr_uimm32(uint8_t rt, uint8_t rn, uint32_t byte_off) {
	uint32_t imm12 = (byte_off >> 2) & 0xFFFu;
	return 0xB9400000u | (imm12 << 10) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_str_uimm32(uint8_t rt, uint8_t rn, uint32_t byte_off) {
	uint32_t imm12 = (byte_off >> 2) & 0xFFFu;
	return 0xB9000000u | (imm12 << 10) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_ldr_lit64(uint8_t rt, int32_t byte_off) {
	uint32_t imm19 = (uint32_t)((byte_off >> 2) & 0x7FFFF);
	return 0x58000000u | (imm19 << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_movz64(uint8_t rd, uint16_t imm16, uint8_t shift16) {
	return 0xD2800000u | ((uint32_t)(shift16 & 3) << 21) | ((uint32_t)imm16 << 5) | (uint32_t)(rd & 31);
}
inline uint32_t enc_movk64(uint8_t rd, uint16_t imm16, uint8_t shift16) {
	return 0xF2800000u | ((uint32_t)(shift16 & 3) << 21) | ((uint32_t)imm16 << 5) | (uint32_t)(rd & 31);
}
inline uint32_t enc_b(int32_t byte_off) {
	uint32_t imm26 = (uint32_t)((byte_off >> 2) & 0x03FFFFFF);
	return 0x14000000u | imm26;
}
inline uint32_t enc_bl(int32_t byte_off) {
	uint32_t imm26 = (uint32_t)((byte_off >> 2) & 0x03FFFFFF);
	return 0x94000000u | imm26;
}
inline uint32_t enc_br(uint8_t rn) {
	return 0xD61F0000u | ((uint32_t)(rn & 31) << 5);
}
inline uint32_t enc_blr(uint8_t rn) {
	return 0xD63F0000u | ((uint32_t)(rn & 31) << 5);
}
inline uint32_t enc_ret(uint8_t rn = 30) {
	return 0xD65F0000u | ((uint32_t)(rn & 31) << 5);
}
inline uint32_t enc_b_cond(uint8_t cond, int32_t byte_off) {
	uint32_t imm19 = (uint32_t)((byte_off >> 2) & 0x7FFFF);
	return 0x54000000u | (imm19 << 5) | (uint32_t)(cond & 0xF);
}
inline uint32_t enc_cbz_cbnz(bool is_64, bool is_nz, uint8_t rt, int32_t byte_off) {
	uint32_t imm19 = (uint32_t)((byte_off >> 2) & 0x7FFFF);
	return (is_64 ? 0xB4000000u : 0x34000000u) | (is_nz ? 0x01000000u : 0u) |
		(imm19 << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_tbz_tbnz(bool is_nz, uint8_t bit_pos, uint8_t rt, int32_t byte_off) {
	uint32_t b5 = (uint32_t)((bit_pos >> 5) & 1);
	uint32_t b40 = (uint32_t)(bit_pos & 0x1F);
	uint32_t imm14 = (uint32_t)((byte_off >> 2) & 0x3FFF);
	return 0x36000000u | (b5 << 31) | (is_nz ? 0x01000000u : 0u) |
		(b40 << 19) | (imm14 << 5) | (uint32_t)(rt & 31);
}
inline uint32_t enc_mrs_nzcv(uint8_t rt) { return 0xD53B4200u | (uint32_t)(rt & 31); }
inline uint32_t enc_msr_nzcv(uint8_t rt) { return 0xD51B4200u | (uint32_t)(rt & 31); }
inline uint32_t enc_cmp_reg(uint8_t rn, uint8_t rm) {
	return 0xEB00001Fu | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5);
}
inline uint32_t enc_orr_x_imm2(uint8_t rd, uint8_t rn) {
	// ORR Xd, Xn, #2 (N=1, immr=63, imms=0)
	return 0xB27F0000u | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rd & 31);
}
inline uint32_t enc_autia_sp(uint8_t rd) { return 0xDAC113E0u | (uint32_t)(rd & 31); }
inline uint32_t enc_autib_sp(uint8_t rd) { return 0xDAC117E0u | (uint32_t)(rd & 31); }
inline uint32_t enc_autia(uint8_t rd, uint8_t rn) {
	return 0xDAC11000u | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rd & 31);
}
inline uint32_t enc_autib(uint8_t rd, uint8_t rn) {
	return 0xDAC11400u | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rd & 31);
}
inline uint32_t enc_autiza(uint8_t rd) { return 0xDAC133E0u | (uint32_t)(rd & 31); }
inline uint32_t enc_autizb(uint8_t rd) { return 0xDAC137E0u | (uint32_t)(rd & 31); }

bool can_branch26(uintptr_t from, uintptr_t to);
bool patch_b_at(uint8_t* insn_at, uintptr_t target);
bool patch_cond_branch_at(uint8_t* insn_at, uintptr_t target);
bool emit_mov_imm64(A64Buf& buf, uint8_t rd, uint64_t val);

}  // namespace aarch64
}  // namespace jitvm

#endif
