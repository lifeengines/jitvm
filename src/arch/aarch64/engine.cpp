#include "arch/aarch64/internal.hpp"
#include "arch/aarch64/cache.hpp"
#include "arch/backend.h"

#include "platform/lock.hpp"
#include "platform/memory.hpp"
#include "platform/thread_ctx.hpp"

#include <jitvm/jitvm_aarch64.h>

#include <string.h>

extern "C" {
extern uintptr_t jitvm_a64_inst_entry_ptr;
extern uintptr_t jitvm_a64_nofilter_ptr;

void jitvm_a64_enter(void);
void jitvm_a64_hook_inst(void);
void jitvm_a64_hook_flow(void);
void jitvm_a64_hook_exit(void);
void jitvm_a64_link_entry(void);
void jitvm_a64_leave(void);

jitvm::aarch64::ThreadCtx* jitvm_a64_enter_prepare(void);
void jitvm_a64_hook(jitvm_regs_aarch64* image, int kind);
uintptr_t jitvm_a64_op_link(void);
}

namespace jitvm {
namespace aarch64 {
namespace {

uintptr_t g_inst_entry = 0;
uintptr_t g_flow_entry = 0;
uintptr_t g_monitor_body = 0;
uintptr_t g_flow_body = 0;
uintptr_t g_nofilter = 0;
uintptr_t g_flow_nofilter = 0;
uintptr_t g_exit_cb = 0;
uintptr_t g_error = 0;
uintptr_t g_tail4 = 0;
uintptr_t g_tail4_x16_saved = 0;

uint32_t* g_inst_patch = nullptr;
uint32_t* g_flow_patch = nullptr;
uint32_t g_inst_skip_filter = 0;
uint32_t g_inst_skip_all = 0;
uint32_t g_flow_skip_filter = 0;
uint32_t g_flow_skip_all = 0;

jitvm_hook g_on_inst = nullptr;
jitvm_hook g_on_flow = nullptr;
jitvm_hook g_on_exit = nullptr;
jitvm_enter_fn g_enter = nullptr;

struct TranslateFaultRec {
	uintptr_t ip;
	uint32_t why;
	uint32_t blocks;
	uint32_t used;
	uint32_t reserved;
} g_translate_fault;

// UBFX X16, X16, #lsb, #width
uint32_t enc_ubfx64(uint8_t rd, uint8_t rn, uint8_t lsb, uint8_t width) {
	uint32_t immr = lsb & 63u;
	uint32_t imms = (uint32_t)(lsb + width - 1) & 63u;
	return 0xD3400000u | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rd & 31);
}

// LSR Xd, Xn, #shift => UBFM Xd, Xn, #shift, #63
uint32_t enc_lsr64(uint8_t rd, uint8_t rn, uint8_t shift) {
	return 0xD340FC00u | ((uint32_t)(shift & 63u) << 16) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rd & 31);
}

// LDR Xt, [Xn, Xm, LSL #3]
uint32_t enc_ldr_reg_lsl3(uint8_t rt, uint8_t rn, uint8_t rm) {
	return 0xF8607800u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rt & 31);
}

// ADD Xd, Xn, #imm12
uint32_t enc_add_imm64(uint8_t rd, uint8_t rn, uint16_t imm12) {
	return 0x91000000u | ((uint32_t)(imm12 & 0xFFFu) << 10) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(rd & 31);
}

uintptr_t make_error() {
	A64Buf buf = begin_code(16);
	if (!buf.ok())
		return 0;
	buf.emit32(enc_bti_jc());
	buf.emit32(enc_brk(0xdead));
	finish_code(buf);
	return (uintptr_t)buf.start;
}

uintptr_t make_tail4(bool x16_saved) {
	A64Buf buf = begin_code(32);
	if (!buf.ok())
		return 0;
	buf.emit32(enc_bti_jc());
	if (!x16_saved)
		buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_TMP0));
	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	buf.emit32(enc_add_imm64(16, 16, 4));
	buf.emit32(enc_str_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	uint8_t* b_at = buf.p;
	buf.emit32(enc_b(0));
	patch_b_at(b_at, g_inst_entry);
	finish_code(buf);
	return (uintptr_t)buf.start;
}

uintptr_t make_exit_callback() {
	A64Buf buf = begin_code(32);
	if (!buf.ok())
		return 0;
	buf.emit32(enc_bti_jc());
	buf.emit_ldr_lit_u64(16, (uint64_t)(uintptr_t)&jitvm_a64_hook_exit);
	buf.emit32(enc_br(16));
	buf.flush_literals();
	finish_code(buf);
	return (uintptr_t)buf.start;
}

// Emit inline 4-level radix lookup into buf (never touches NZCV or SP).
// Invariant on entry: x18 = ThreadCtx*, guest x16 saved in [x18, #CTX_TMP0].
// Preserves guest x17 in [x18, #CTX_TMP1].
bool emit_radix_lookup(A64Buf& buf, uint8_t** miss_b_out) {
	buf.emit32(enc_str_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_PC));

	// Alignment check: bit 0 or bit 1 set -> miss (tbnz w16, #0 / #1).
	uint8_t* miss_unaligned0 = buf.p;
	buf.emit32(enc_tbz_tbnz(true, 0, 16, 0));
	uint8_t* miss_unaligned1 = buf.p;
	buf.emit32(enc_tbz_tbnz(true, 1, 16, 0));

	// Upper 16 bits check: pc >> 48 != 0 -> miss.
	buf.emit32(enc_lsr64(17, 16, 48));
	uint8_t* miss_hi = buf.p;
	buf.emit32(enc_cbz_cbnz(true, true, 17, 0));

	// Level 0: t1 = g_l0[pc[47:36]]
	buf.emit_ldr_lit_u64(17, (uint64_t)cache_root_addr());
	buf.emit32(enc_ubfx64(16, 16, 36, 12));
	buf.emit32(enc_ldr_reg_lsl3(17, 17, 16));
	uint8_t* miss_l0 = buf.p;
	buf.emit32(enc_cbz_cbnz(true, false, 17, 0));

	// Level 1: t2 = t1[pc[35:24]]
	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	buf.emit32(enc_ubfx64(16, 16, 24, 12));
	buf.emit32(enc_ldr_reg_lsl3(17, 17, 16));
	uint8_t* miss_l1 = buf.p;
	buf.emit32(enc_cbz_cbnz(true, false, 17, 0));

	// Level 2: t3 = t2[pc[23:12]]
	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	buf.emit32(enc_ubfx64(16, 16, 12, 12));
	buf.emit32(enc_ldr_reg_lsl3(17, 17, 16));
	uint8_t* miss_l2 = buf.p;
	buf.emit32(enc_cbz_cbnz(true, false, 17, 0));

	// Level 3: stub = t3[pc[11:2]]
	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_PC));
	buf.emit32(enc_ubfx64(16, 16, 2, 10));
	buf.emit32(enc_ldr_reg_lsl3(16, 17, 16));
	uint8_t* miss_l3 = buf.p;
	buf.emit32(enc_cbz_cbnz(true, false, 16, 0));

	// Hit: restore guest x17 and jump to stub (stub starts with BTI JC and restores x16).
	buf.emit32(enc_ldr_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
	buf.emit32(enc_br(16));

	// Miss path: restore guest x17 and jump via X16 to jitvm_a64_link_entry.
	uintptr_t miss_at = (uintptr_t)buf.p;
	patch_cond_branch_at(miss_unaligned0, miss_at);
	patch_cond_branch_at(miss_unaligned1, miss_at);
	patch_cond_branch_at(miss_hi, miss_at);
	patch_cond_branch_at(miss_l0, miss_at);
	patch_cond_branch_at(miss_l1, miss_at);
	patch_cond_branch_at(miss_l2, miss_at);
	patch_cond_branch_at(miss_l3, miss_at);
	buf.emit32(enc_ldr_uimm64(17, A64_CTX_REG, CTX_OFF_TMP1));
	buf.emit_ldr_lit_u64(16, (uint64_t)(uintptr_t)&jitvm_a64_link_entry);
	buf.emit32(enc_br(16));
	if (miss_b_out)
		*miss_b_out = nullptr;
	return buf.ok();
}

uintptr_t emit_dispatch(int kind) {
	A64Buf buf = begin_code(256);
	if (!buf.ok())
		return error_proc();

	uintptr_t entry = (uintptr_t)buf.start;
	buf.emit32(enc_bti_jc());
	uint32_t* patch_insn = (uint32_t*)buf.p;
	// Slot at entry + 4: NOP (MONITOR_ALL) / B monitor_body (SKIP_FILTER) / B nofilter (OFF).
	buf.emit32(enc_nop());

	// Filter path (reached when patch_insn == NOP): jump to [x18, #CTX_FILTER]
	buf.emit32(enc_ldr_uimm64(16, A64_CTX_REG, CTX_OFF_FILTER));
	buf.emit32(enc_br(16));

	uintptr_t body = (uintptr_t)buf.p;
	buf.emit32(enc_bti_jc());
	buf.emit_ldr_lit_u64(16,
		(uint64_t)(uintptr_t)(kind == 0 ? &jitvm_a64_hook_inst : &jitvm_a64_hook_flow));
	buf.emit32(enc_br(16));

	uintptr_t nofilter = (uintptr_t)buf.p;
	buf.emit32(enc_bti_jc());
	if (!emit_radix_lookup(buf, nullptr))
		return error_proc();

	if (!buf.flush_literals())
		return error_proc();
	finish_code(buf);

	uint32_t skip_filter = enc_b((int32_t)(body - (uintptr_t)patch_insn));
	uint32_t skip_all = enc_b((int32_t)(nofilter - (uintptr_t)patch_insn));

	if (kind == 0) {
		g_inst_patch = patch_insn;
		g_inst_skip_filter = skip_filter;
		g_inst_skip_all = skip_all;
		g_monitor_body = body;
		g_nofilter = nofilter;
	} else {
		g_flow_patch = patch_insn;
		g_flow_skip_filter = skip_filter;
		g_flow_skip_all = skip_all;
		g_flow_body = body;
		g_flow_nofilter = nofilter;
	}
	return entry;
}

void patch_monitor(uint32_t* patch_at, uint32_t skip_filter_b, uint32_t skip_all_b, jitvm_monitor state) {
	if (!patch_at)
		return;
	uint32_t insn = enc_nop();
	if (state == JITVM_MONITOR_OFF)
		insn = skip_all_b;
	else if (state == JITVM_MONITOR_SKIP_FILTER)
		insn = skip_filter_b;
	__atomic_store_n(patch_at, insn, __ATOMIC_RELEASE);
	code_flush(patch_at, 4);
}

jitvm_monitor read_monitor(const uint32_t* patch_at, uint32_t skip_filter_b, uint32_t skip_all_b) {
	if (!patch_at)
		return JITVM_MONITOR_OFF;
	uint32_t insn = __atomic_load_n(patch_at, __ATOMIC_ACQUIRE);
	if (insn == enc_nop())
		return JITVM_MONITOR_ALL;
	if (insn == skip_filter_b)
		return JITVM_MONITOR_SKIP_FILTER;
	if (insn == skip_all_b)
		return JITVM_MONITOR_OFF;
	return JITVM_MONITOR_OFF;
}

ThreadCtx* current_ctx() {
	return (ThreadCtx*)thread_ctx_block();
}

void ensure_vstack(ThreadCtx* ctx) {
	if (!ctx || ctx->vstack)
		return;
	const size_t bytes = 0x40000; // 256 KB
	uint8_t* block = (uint8_t*)stack_alloc(bytes);
	if (!block)
		return;
	uintptr_t top = (uintptr_t)block + bytes;
	top &= ~(uintptr_t)15;
	top -= 0x40;
	top &= ~(uintptr_t)15;
	ctx->vstack = top;
}

int role_slot(int role) {
	switch (role) {
	case ROLE_FLAGS: return SLOT_FLAGS;
	case ROLE_DATA: return SLOT_DATA;
	case ROLE_FILTER: return SLOT_FILTER;
	case ROLE_IP: return SLOT_IP;
	case ROLE_SAVED_RSI: return SLOT_SAVED_X18;
	case ROLE_STACK: return SLOT_STACK;
	case ROLE_FLOWTYPE: return SLOT_FLOWTYPE;
	case ROLE_FLOWIP: return SLOT_FLOWIP;
	default: return SLOT_FLAGS;
	}
}

jitvm_enter_fn prepare(const jitvm_config* cfg) {
	LockGuard guard(code_lock());
	if (g_enter)
		return g_enter;
	ThreadCtx* ctx = current_ctx();
	if (!ctx)
		return nullptr;
	ensure_vstack(ctx);
	g_on_inst = cfg->on_inst;
	g_on_flow = cfg->on_flow;
	g_on_exit = cfg->on_exit;

	g_error = make_error();
	g_exit_cb = make_exit_callback();
	g_inst_entry = emit_dispatch(0);
	if (g_on_flow)
		g_flow_entry = emit_dispatch(1);
	g_tail4 = make_tail4(false);
	g_tail4_x16_saved = make_tail4(true);

	jitvm_a64_inst_entry_ptr = g_inst_entry;
	jitvm_a64_nofilter_ptr = g_nofilter;

	if (!ctx->filter)
		ctx->filter = g_monitor_body;

	patch_monitor(g_inst_patch, g_inst_skip_filter, g_inst_skip_all, JITVM_MONITOR_SKIP_FILTER);
	patch_monitor(g_flow_patch, g_flow_skip_filter, g_flow_skip_all, JITVM_MONITOR_SKIP_FILTER);

	g_enter = (jitvm_enter_fn)&jitvm_a64_enter;
	return g_enter;
}

uintptr_t role_load(int role) {
	thread_bind();
	return thread_load(ctx_off(role_slot(role)));
}

void role_store(int role, uintptr_t value) {
	thread_bind();
	thread_store(ctx_off(role_slot(role)), value);
}

void role_or(uintptr_t flags) {
	thread_bind();
	thread_or_flags(flags);
}

void role_and(uintptr_t mask) {
	thread_bind();
	thread_and_flags(mask);
}

void set_inst_monitor(jitvm_monitor state) {
	patch_monitor(g_inst_patch, g_inst_skip_filter, g_inst_skip_all, state);
}

void set_flow_monitor(jitvm_monitor state) {
	patch_monitor(g_flow_patch, g_flow_skip_filter, g_flow_skip_all, state);
}

jitvm_monitor inst_monitor() {
	return read_monitor(g_inst_patch, g_inst_skip_filter, g_inst_skip_all);
}

jitvm_monitor flow_monitor() {
	return read_monitor(g_flow_patch, g_flow_skip_filter, g_flow_skip_all);
}

uintptr_t get_monitor_body() { return g_monitor_body; }
uintptr_t get_nofilter_body() { return g_nofilter; }
uintptr_t get_clean_exit() { return (uintptr_t)&jitvm_a64_leave; }

const Backend g_backend = {
	prepare,
	thread_bind,
	role_load,
	role_store,
	role_or,
	role_and,
	set_inst_monitor,
	set_flow_monitor,
	inst_monitor,
	flow_monitor,
	get_monitor_body,
	get_nofilter_body,
	get_clean_exit,
};

}  // namespace

A64Buf begin_code(uint32_t cap) {
	uint8_t* p = code_alloc(cap);
	if (p)
		code_grow(p, cap);
	A64Buf buf;
	memset(&buf, 0, sizeof(buf));
	buf.start = p;
	buf.p = p;
	buf.end = p ? p + cap : nullptr;
	return buf;
}

void finish_code(A64Buf& buf) {
	if (!buf.start || !buf.p)
		return;
	code_rewind(buf.start, (uint32_t)(buf.end - buf.start), (uint32_t)buf.used());
	code_flush(buf.start, buf.used());
}

void abandon_code(A64Buf& buf) {
	if (!buf.start)
		return;
	code_rewind(buf.start, (uint32_t)(buf.end - buf.start), 0);
	buf.start = nullptr;
	buf.p = nullptr;
	buf.end = nullptr;
}

uintptr_t inst_entry_proc() { return g_inst_entry; }
uintptr_t flow_entry_proc() { return g_flow_entry; }
uintptr_t dispatch_target(bool flow) { return (flow && g_flow_entry) ? g_flow_entry : g_inst_entry; }
uintptr_t tail4_proc() { return g_tail4; }
uintptr_t tail4_x16_saved_proc() { return g_tail4_x16_saved; }
uintptr_t exit_callback_proc() { return g_exit_cb; }
uintptr_t error_proc() { return g_error; }
uintptr_t monitor_body() { return g_monitor_body; }
uintptr_t nofilter_body() { return g_nofilter; }
uintptr_t clean_exit() { return (uintptr_t)&jitvm_a64_leave; }
bool flow_enabled() { return g_on_flow != nullptr && g_flow_entry != 0; }

void mark_translate_fault(uintptr_t pc, uint32_t why) {
	g_translate_fault.ip = pc;
	g_translate_fault.why = why;
	code_account(&g_translate_fault.blocks, &g_translate_fault.used, &g_translate_fault.reserved);
}

const Backend* backend() {
	return &g_backend;
}

}  // namespace aarch64

const Backend* active_backend() {
	return aarch64::backend();
}

}  // namespace jitvm

extern "C" jitvm::aarch64::ThreadCtx* jitvm_a64_enter_prepare(void) {
	uint32_t err = jitvm::host_error();
	jitvm::aarch64::ThreadCtx* ctx = jitvm::aarch64::current_ctx();
	if (!ctx) {
		jitvm::host_set_error(err);
		return nullptr;
	}
	jitvm::aarch64::ensure_vstack(ctx);
	if (!ctx->filter)
		ctx->filter = jitvm::aarch64::monitor_body();
	jitvm::host_set_error(err);
	return ctx;
}

extern "C" void jitvm_a64_hook(jitvm_regs_aarch64* image, int kind) {
	if (!image)
		return;
	jitvm_guest_state state;
	memset(&state, 0, sizeof(state));
	state.machine = JITVM_MACHINE_AARCH64;
	state.regs.aarch64 = image;
	image->last_error = jitvm::host_error();

	jitvm_hook cb = jitvm::aarch64::g_on_inst;
	if (kind == 1)
		cb = jitvm::aarch64::g_on_flow;
	else if (kind == 2)
		cb = jitvm::aarch64::g_on_exit;
	if (cb)
		cb(&state);

	jitvm::host_set_error(image->last_error);
}

extern "C" uintptr_t jitvm_a64_op_link(void) {
	uint32_t err = jitvm::host_error();
	jitvm::aarch64::ThreadCtx* ctx = jitvm::aarch64::current_ctx();
	uintptr_t pc = ctx ? ctx->pc : 0;
	uintptr_t proc = 0;
	{
		jitvm::LockGuard guard(jitvm::code_lock());
		proc = jitvm::aarch64::cache_lookup(pc);
		if (!proc)
			proc = jitvm::aarch64::translate_insn(pc);
	}
	if (!proc)
		proc = jitvm::aarch64::error_proc();
	jitvm::host_set_error(err);
	return proc;
}

extern "C" void* jitvm_aarch64_translated_proc(uintptr_t guest_pc) {
	return (void*)jitvm::aarch64::cache_lookup(guest_pc);
}

extern "C" uint32_t jitvm_aarch64_last_fault(uintptr_t* ip, uint32_t* blocks, uint32_t* used, uint32_t* reserved) {
	if (ip)
		*ip = jitvm::aarch64::g_translate_fault.ip;
	if (blocks)
		*blocks = jitvm::aarch64::g_translate_fault.blocks;
	if (used)
		*used = jitvm::aarch64::g_translate_fault.used;
	if (reserved)
		*reserved = jitvm::aarch64::g_translate_fault.reserved;
	return jitvm::aarch64::g_translate_fault.why;
}

extern "C" void jitvm_aarch64_code_stats(uint32_t* blocks, uint32_t* used, uint32_t* reserved) {
	jitvm::code_account(blocks, used, reserved);
}
