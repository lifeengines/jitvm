#ifndef JITVM_AARCH64_LAYOUT_HPP
#define JITVM_AARCH64_LAYOUT_HPP

#include <stddef.h>
#include <stdint.h>

namespace jitvm {
namespace aarch64 {

enum Slot {
	SLOT_FLAGS = 0,
	SLOT_DATA = 1,
	SLOT_FILTER = 2,
	SLOT_IP = 3,
	SLOT_SAVED_X18 = 4,
	SLOT_STACK = 5,
	SLOT_TMP0 = 6,
	SLOT_TMP1 = 7,
	SLOT_FLOWTYPE = 8,
	SLOT_FLOWIP = 9,
	SLOT_HOST_FPCR = 10,
	SLOT_TMP2 = 11
};

struct alignas(16) ThreadCtx {
	uintptr_t flags;      // 0x00: JITVM_FLAG_EXIT (bit 0), JITVM_FLAG_MATCH (bit 1)
	uintptr_t data;       // 0x08: user per-thread data
	uintptr_t filter;     // 0x10: current address filter entry
	uintptr_t pc;         // 0x18: current/next guest instruction pointer
	uintptr_t saved_x18;  // 0x20: saved host X18 on VM entry
	uintptr_t vstack;     // 0x28: private translator/hook stack top (16B aligned)
	uintptr_t tmp0;       // 0x30: scratch slot (saved guest x16)
	uintptr_t tmp1;       // 0x38: scratch slot (saved guest x17)
	uintptr_t flow_type;  // 0x40: last jitvm_flow
	uintptr_t flow_ip;    // 0x48: source pc of last control-flow transfer
	uintptr_t host_fpcr;  // 0x50: saved host FPCR on VM entry
	uintptr_t tmp2;       // 0x58: scratch slot (saved guest sp / nzcv)
};

static constexpr uint32_t CTX_OFF_FLAGS = 0x00;
static constexpr uint32_t CTX_OFF_DATA = 0x08;
static constexpr uint32_t CTX_OFF_FILTER = 0x10;
static constexpr uint32_t CTX_OFF_PC = 0x18;
static constexpr uint32_t CTX_OFF_SAVED_X18 = 0x20;
static constexpr uint32_t CTX_OFF_STACK = 0x28;
static constexpr uint32_t CTX_OFF_TMP0 = 0x30;
static constexpr uint32_t CTX_OFF_TMP1 = 0x38;
static constexpr uint32_t CTX_OFF_FLOWTYPE = 0x40;
static constexpr uint32_t CTX_OFF_FLOWIP = 0x48;
static constexpr uint32_t CTX_OFF_HOST_FPCR = 0x50;
static constexpr uint32_t CTX_OFF_TMP2 = 0x58;

static_assert(offsetof(ThreadCtx, flags) == CTX_OFF_FLAGS, "ThreadCtx::flags offset mismatch");
static_assert(offsetof(ThreadCtx, data) == CTX_OFF_DATA, "ThreadCtx::data offset mismatch");
static_assert(offsetof(ThreadCtx, filter) == CTX_OFF_FILTER, "ThreadCtx::filter offset mismatch");
static_assert(offsetof(ThreadCtx, pc) == CTX_OFF_PC, "ThreadCtx::pc offset mismatch");
static_assert(offsetof(ThreadCtx, saved_x18) == CTX_OFF_SAVED_X18, "ThreadCtx::saved_x18 offset mismatch");
static_assert(offsetof(ThreadCtx, vstack) == CTX_OFF_STACK, "ThreadCtx::vstack offset mismatch");
static_assert(offsetof(ThreadCtx, tmp0) == CTX_OFF_TMP0, "ThreadCtx::tmp0 offset mismatch");
static_assert(offsetof(ThreadCtx, tmp1) == CTX_OFF_TMP1, "ThreadCtx::tmp1 offset mismatch");
static_assert(offsetof(ThreadCtx, flow_type) == CTX_OFF_FLOWTYPE, "ThreadCtx::flow_type offset mismatch");
static_assert(offsetof(ThreadCtx, flow_ip) == CTX_OFF_FLOWIP, "ThreadCtx::flow_ip offset mismatch");
static_assert(offsetof(ThreadCtx, host_fpcr) == CTX_OFF_HOST_FPCR, "ThreadCtx::host_fpcr offset mismatch");
static_assert(offsetof(ThreadCtx, tmp2) == CTX_OFF_TMP2, "ThreadCtx::tmp2 offset mismatch");

constexpr int A64_CTX_REG = 18;
constexpr int A64_TMP0_REG = 16;
constexpr int A64_TMP1_REG = 17;

inline uint32_t ctx_off(int slot) {
	return (uint32_t)slot * (uint32_t)sizeof(uintptr_t);
}

// Scheme A: X18 holds ThreadCtx*. Abstracted here for future Scheme B portability.
inline uint32_t emit_load_ctx_ptr(int dst_reg) {
	if (dst_reg == A64_CTX_REG)
		return 0xD503201Fu; // NOP
	// MOV Xd, X18 => ORR Xd, XZR, X18
	return 0xAA0003E0u | ((uint32_t)(A64_CTX_REG & 31) << 16) | (uint32_t)(dst_reg & 31);
}

}  // namespace aarch64
}  // namespace jitvm

#endif
