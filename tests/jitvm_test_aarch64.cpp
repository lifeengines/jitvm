#include <jitvm/jitvm.h>
#include <jitvm/jitvm_aarch64.h>

#include <atomic>
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define NOINLINE __attribute__((noinline))

struct alignas(16) A64Regs {
	uint64_t x[31];
	uint64_t sp;
	uint64_t nzcv;
	uint64_t fpcr;
	uint8_t q[32][16];
};

static_assert(offsetof(A64Regs, sp) == 0x0F8, "A64Regs::sp offset mismatch");
static_assert(offsetof(A64Regs, nzcv) == 0x100, "A64Regs::nzcv offset mismatch");
static_assert(offsetof(A64Regs, fpcr) == 0x108, "A64Regs::fpcr offset mismatch");
static_assert(offsetof(A64Regs, q) == 0x110, "A64Regs::q offset mismatch");

extern "C" {
A64Regs* g_active_regs = nullptr;
void* g_active_code = nullptr;
void* g_enter_proc = nullptr;
uintptr_t g_guest_stack_top = 0;
uintptr_t g_saved_sp = 0;
void jitvm_run_native(void);
void jitvm_run_vm(void);
void jitvm_vm_resume(void);
}

alignas(16) static uint8_t g_guest_stack[1 << 16];

static const uintptr_t kNoStop = ~(uintptr_t)0;
enum { kLogCap = 8192 };

struct InstRec { uintptr_t pc; };
struct FlowRec { uintptr_t insn; uintptr_t dest; uintptr_t type; };

static InstRec g_inst[kLogCap];
static int g_inst_n = 0;
static FlowRec g_flow[kLogCap];
static int g_flow_n = 0;
static int g_abort = 0;
static int g_exit_cb = 0;
static int g_inst_limit = 200000;
static uintptr_t g_stop_pc = 0;
static int g_passed = 0;
static int g_failed = 0;
static A64Regs g_last_vm;
static const char* g_test = "";
static const char* g_filter = nullptr;
static uint8_t* g_code = nullptr;
static size_t g_code_off = 0;
static const size_t g_code_cap = 0x100000; // 1 MB bump arena so each test gets unique PCs
static jitvm_enter_fn g_enter = nullptr;

// Optional callback behaviors for specialized tests
static int g_clobber_simd = 0;
static int g_modify_x0_on_inst = 0;
static uintptr_t g_modify_target_pc = 0;
static uintptr_t g_redirect_from_pc = 0;
static uintptr_t g_redirect_to_pc = 0;
static int g_seen_errno_in_cb = 0;
static int g_capture_errno = 0;
static int g_write_errno_in_cb = 0;

static sigjmp_buf g_jump;
static struct sigaction g_old_trap;
static struct sigaction g_old_segv;
static struct sigaction g_old_ill;
static void on_signal(int) { siglongjmp(g_jump, 1); }

static void fail(int line, const char* msg) {
	printf("  FAIL %s(%d): %s\n", g_test, line, msg);
	g_failed++;
}

#define REQUIRE(cond) do { if (!(cond)) { fail(__LINE__, #cond); return; } } while (0)

static void note_stop(uintptr_t pc) {
	if (g_stop_pc != kNoStop && pc == g_stop_pc)
		jitvm_set_exit_flag();
	if (g_inst_n + g_flow_n > g_inst_limit) {
		g_abort = 1;
		jitvm_set_exit_flag();
	}
}

static void on_inst(jitvm_guest_state* state) {
	if (!state || !state->regs.aarch64)
		return;
	if (g_clobber_simd) {
		// Clobber caller-saved & callee-saved SIMD registers in C++ callback.
		uint8_t zero[16] = {};
		__asm__ volatile(
			"ld1 {v0.16b}, [%0]\n"
			"ld1 {v1.16b}, [%0]\n"
			"ld1 {v8.16b}, [%0]\n"
			"ld1 {v15.16b}, [%0]\n"
			"ld1 {v16.16b}, [%0]\n"
			"ld1 {v31.16b}, [%0]\n"
			: : "r"(zero) : "v0", "v1", "v8", "v15", "v16", "v31", "memory");
	}
	if (g_capture_errno) {
		g_seen_errno_in_cb = (int)state->regs.aarch64->last_error;
	}
	if (g_write_errno_in_cb) {
		state->regs.aarch64->last_error = (uint32_t)g_write_errno_in_cb;
	}
	uintptr_t pc = (uintptr_t)state->regs.aarch64->pc;
	if (g_modify_x0_on_inst && pc == g_modify_target_pc) {
		state->regs.aarch64->x[0] = 0xCAFEBABE12345678ULL;
	}
	if (g_redirect_from_pc && pc == g_redirect_from_pc) {
		state->regs.aarch64->pc = g_redirect_to_pc;
		pc = g_redirect_to_pc;
	}
	if (g_inst_n < kLogCap)
		g_inst[g_inst_n++].pc = pc;
	note_stop(pc);
}

static void on_flow(jitvm_guest_state* state) {
	if (!state || !state->regs.aarch64)
		return;
	uintptr_t pc = (uintptr_t)state->regs.aarch64->pc;
	if (g_flow_n < kLogCap) {
		g_flow[g_flow_n].insn = jitvm_last_flow_ip();
		g_flow[g_flow_n].dest = pc;
		g_flow[g_flow_n].type = jitvm_last_flow_type();
		g_flow_n++;
	}
	note_stop(pc);
}

static void on_exit(jitvm_guest_state* state) {
	g_exit_cb++;
	if (!state || !state->regs.aarch64)
		return;
	uintptr_t pc = (uintptr_t)state->regs.aarch64->pc;
	if (pc && (*(const uint32_t*)pc & 0xFFE0001Fu) == 0xD4200000u) {
		// Skip BRK #imm and resume at pc + 4.
		state->regs.aarch64->pc = pc + 4;
	}
}

static void fill_regs(A64Regs* r) {
	memset(r, 0, sizeof(*r));
	for (int i = 0; i < 30; i++)
		r->x[i] = 0x10000000ULL * (uint64_t)(i + 1) + (uint64_t)(i + 1);
	r->x[18] = 0; // reserved on Android
	r->x[30] = 0;
	r->nzcv = 0;
	r->fpcr = 0;
	for (int v = 0; v < 32; v++) {
		for (int b = 0; b < 16; b++)
			r->q[v][b] = (uint8_t)((v * 17 + b) & 0xFF);
	}
}

static void flush_code(void* p, size_t n) {
	__builtin___clear_cache((char*)p, (char*)p + n);
}

static void* publish(const uint32_t* insns, size_t count) {
	if (!g_code) {
		g_code = (uint8_t*)mmap(nullptr, g_code_cap, PROT_READ | PROT_WRITE | PROT_EXEC,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (g_code == MAP_FAILED)
			g_code = nullptr;
		if (!g_code)
			return nullptr;
		g_code_off = 0;
	}
	size_t bytes = (count + 16) * 4;
	size_t aligned = (bytes + 63u) & ~(size_t)63u;
	if (g_code_off + aligned > g_code_cap)
		return nullptr;
	uint8_t* slot = g_code + g_code_off;
	g_code_off += aligned;
	for (size_t i = 0; i < count + 16; i++)
		((uint32_t*)slot)[i] = 0xD4200000u; // BRK #0
	memcpy(slot, insns, count * 4);
	flush_code(slot, (count + 16) * 4);
	return slot;
}

static int exec_call(void (*fn)(void)) {
	struct sigaction act;
	memset(&act, 0, sizeof(act));
	act.sa_handler = on_signal;
	sigaction(SIGTRAP, &act, &g_old_trap);
	sigaction(SIGSEGV, &act, &g_old_segv);
	sigaction(SIGILL, &act, &g_old_ill);
	int rc = 0;
	if (sigsetjmp(g_jump, 1) == 0)
		fn();
	else
		rc = 1;
	sigaction(SIGTRAP, &g_old_trap, nullptr);
	sigaction(SIGSEGV, &g_old_segv, nullptr);
	sigaction(SIGILL, &g_old_ill, nullptr);
	return rc;
}

static int exec_native(void* code, A64Regs* regs) {
	g_active_regs = regs;
	g_active_code = code;
	return exec_call(jitvm_run_native);
}

static int exec_vm(void* code, A64Regs* regs, uintptr_t stop) {
	g_active_regs = regs;
	g_active_code = code;
	g_stop_pc = stop ? stop : (uintptr_t)&jitvm_vm_resume;
	g_inst_n = 0;
	g_flow_n = 0;
	g_abort = 0;
	g_exit_cb = 0;
	jitvm_set_guest_ip((uintptr_t)code);
	jitvm_clear_exit_flag();
	return exec_call(jitvm_run_vm);
}

static bool same_regs(const A64Regs& native, const A64Regs& vm) {
	bool ok = true;
	for (int i = 0; i <= 29; i++) {
		if (i == 18) // host platform register
			continue;
		if (i == 16 || i == 17) // IP0/IP1 used by jitvm_a64_leave / jitvm_run_native exit trampolines
			continue;
		if (native.x[i] != vm.x[i]) {
			printf("  reg x%d native=0x%llx vm=0x%llx\n", i,
				(unsigned long long)native.x[i], (unsigned long long)vm.x[i]);
			ok = false;
		}
	}
	if ((native.nzcv & 0xF0000000ULL) != (vm.nzcv & 0xF0000000ULL)) {
		printf("  nzcv native=0x%llx vm=0x%llx\n",
			(unsigned long long)native.nzcv, (unsigned long long)vm.nzcv);
		ok = false;
	}
	if (native.sp != vm.sp) {
		printf("  sp native=0x%llx vm=0x%llx\n",
			(unsigned long long)native.sp, (unsigned long long)vm.sp);
		ok = false;
	}
	return ok;
}

static void dump_trace() {
	printf("  inst %d flow %d exit %d\n", g_inst_n, g_flow_n, g_exit_cb);
	int n = g_inst_n < 10 ? g_inst_n : 10;
	for (int i = 0; i < n; i++)
		printf("  inst %p\n", (void*)g_inst[i].pc);
	n = g_flow_n < 10 ? g_flow_n : 10;
	for (int i = 0; i < n; i++)
		printf("  flow type %u %p -> %p\n", (unsigned)g_flow[i].type,
			(void*)g_flow[i].insn, (void*)g_flow[i].dest);
}

static bool diff_code(const uint32_t* insns, size_t count, const A64Regs& seed,
	const void* mem = nullptr, size_t mem_n = 0, uint8_t* native_mem = nullptr, uint8_t* vm_mem = nullptr) {
	void* code = publish(insns, count);
	if (!code) {
		fail(__LINE__, "publish");
		return false;
	}
	A64Regs native = seed;
	A64Regs vm = seed;
	uintptr_t native_base = 0;
	uintptr_t vm_base = 0;
	if (mem && mem_n) {
		memcpy(native_mem, mem, mem_n);
		memcpy(vm_mem, mem, mem_n);
		native_base = (uintptr_t)native_mem;
		vm_base = (uintptr_t)vm_mem;
		native.x[1] = native_base;
		vm.x[1] = vm_base;
	}
	if (exec_native(code, &native) != 0) {
		fail(__LINE__, "native exec");
		return false;
	}
	if (exec_vm(code, &vm, 0) != 0) {
		dump_trace();
		fail(__LINE__, "vm exec");
		return false;
	}
	if (g_abort) {
		dump_trace();
		fail(__LINE__, "vm abort");
		return false;
	}
	if (mem && mem_n) {
		if ((native.x[1] - native_base) != (vm.x[1] - vm_base)) {
			fail(__LINE__, "x1 base drift");
			return false;
		}
		native.x[1] = 0;
		vm.x[1] = 0;
	}
	if (!same_regs(native, vm)) {
		dump_trace();
		fail(__LINE__, "regs differ");
		return false;
	}
	if (mem && mem_n && memcmp(native_mem, vm_mem, mem_n) != 0) {
		fail(__LINE__, "memory differs");
		return false;
	}
	g_last_vm = vm;
	return true;
}

static bool diff_fn(void* fn, const A64Regs& seed) {
	A64Regs native = seed;
	A64Regs vm = seed;
	if (exec_native(fn, &native) != 0) {
		fail(__LINE__, "native fn");
		return false;
	}
	if (exec_vm(fn, &vm, 0) != 0) {
		dump_trace();
		fail(__LINE__, "vm fn");
		return false;
	}
	if (g_abort || !same_regs(native, vm)) {
		dump_trace();
		fail(__LINE__, "fn regs differ");
		return false;
	}
	g_last_vm = vm;
	return true;
}

static void restore_monitor() {
	jitvm_set_inst_monitor(JITVM_MONITOR_SKIP_FILTER);
	jitvm_set_flow_monitor(JITVM_MONITOR_SKIP_FILTER);
	jitvm_set_filter(jitvm_default_filter());
	jitvm_clear_exit_flag();
}

// Compiled C guest functions (noinline so full prologue/epilogue/branches are exercised)
NOINLINE int guest_add(int a, int b) {
	volatile int x = a;
	x += b;
	return x;
}

NOINLINE int guest_max(int a, int b) {
	volatile int va = a;
	volatile int vb = b;
	return (va >= vb) ? va : vb;
}

NOINLINE int guest_leaf(int x) {
	volatile int v = x;
	return v + 3;
}

NOINLINE int guest_nest(int x) {
	volatile int v = guest_leaf(x);
	return v * 5;
}

NOINLINE int guest_sum(int* p, int n) {
	volatile int s = 0;
	for (volatile int i = 0; i < n; i = i + 1)
		s += p[i];
	p[0] = s;
	return s;
}

NOINLINE uint64_t guest_atomic_add(std::atomic<int>* counter, int loops) {
	int sum = 0;
	for (int i = 0; i < loops; i++) {
		sum += counter->fetch_add(3, std::memory_order_acq_rel);
	}
	return (uint64_t)sum;
}

NOINLINE int guest_atomic_cas(std::atomic<int>* val, int expected, int desired) {
	int e = expected;
	if (val->compare_exchange_strong(e, desired))
		return 1;
	return -e;
}

NOINLINE int guest_libc_work(char* buf, size_t cap, int a, int b) {
	int n = snprintf(buf, cap, "jitvm:%d:%d", a, b);
	size_t len = strlen(buf);
	return n + (int)len;
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

static void test_context_slots() {
	uintptr_t ip = jitvm_get_guest_ip();
	uintptr_t data = jitvm_get_data();
	uintptr_t stk = jitvm_get_vstack();
	uintptr_t filt = jitvm_get_filter();
	uintptr_t flags = jitvm_get_flags();
	jitvm_set_guest_ip(0x12345000);
	jitvm_set_data(0x34567000);
	jitvm_set_vstack(0x45678000);
	jitvm_set_filter(0x56789000);
	REQUIRE(jitvm_get_guest_ip() == 0x12345000);
	REQUIRE(jitvm_get_data() == 0x34567000);
	REQUIRE(jitvm_get_vstack() == 0x45678000);
	REQUIRE(jitvm_get_filter() == 0x56789000);
	jitvm_clear_flags(flags | JITVM_FLAG_EXIT | JITVM_FLAG_MATCH);
	jitvm_set_exit_flag();
	REQUIRE((jitvm_get_flags() & JITVM_FLAG_EXIT) != 0);
	jitvm_clear_exit_flag();
	REQUIRE((jitvm_get_flags() & JITVM_FLAG_EXIT) == 0);
	jitvm_set_guest_ip(ip);
	jitvm_set_data(data);
	jitvm_set_vstack(stk);
	jitvm_set_filter(filt);
	jitvm_clear_flags(~flags);
}

static void test_monitor_state() {
	REQUIRE(jitvm_inst_monitor() == JITVM_MONITOR_SKIP_FILTER);
	REQUIRE(jitvm_flow_monitor() == JITVM_MONITOR_SKIP_FILTER);
	jitvm_set_inst_monitor(JITVM_MONITOR_OFF);
	jitvm_set_flow_monitor(JITVM_MONITOR_OFF);
	REQUIRE(jitvm_inst_monitor() == JITVM_MONITOR_OFF);
	REQUIRE(jitvm_flow_monitor() == JITVM_MONITOR_OFF);
	jitvm_set_inst_monitor(JITVM_MONITOR_ALL);
	jitvm_set_flow_monitor(JITVM_MONITOR_ALL);
	REQUIRE(jitvm_inst_monitor() == JITVM_MONITOR_ALL);
	REQUIRE(jitvm_flow_monitor() == JITVM_MONITOR_ALL);
	restore_monitor();
}

static void test_code_space() {
	void* p = jitvm_alloc_code(64);
	REQUIRE(p != nullptr);
	REQUIRE(jitvm_ip_in_code((uintptr_t)p) == 1);
	REQUIRE(jitvm_ip_in_code(1) == 0);
	REQUIRE(jitvm_grow_code(p, 32) == 32);
	REQUIRE(jitvm_grow_code(p, 16) == 0);
}

static void test_alu_and_nzcv() {
	// mov x0, #0x10; add x0, x0, #5; subs x0, x0, #21; cset x2, eq; sub x0, x0, #1; ret
	static const uint32_t kCode[] = {
		0xD2800200, // mov x0, #0x10
		0x91001400, // add x0, x0, #5
		0xF1005400, // subs x0, x0, #21  (sets Z=1, C=1)
		0x9A9F17E2, // cset x2, eq
		0xF1000400, // subs x0, x0, #1   (sets N=1, Z=0, C=0, V=0)
		0xD65F03C0, // ret
	};
	A64Regs seed;
	fill_regs(&seed);
	uint8_t* slot = g_code ? (g_code + g_code_off) : nullptr;
	REQUIRE(diff_code(kCode, sizeof(kCode) / 4, seed));
	REQUIRE(g_last_vm.x[0] == ~0ULL);
	REQUIRE(g_last_vm.x[2] == 1);
	if (slot)
		REQUIRE(jitvm_aarch64_translated_proc((uintptr_t)slot) != nullptr);
}

static void test_memory_ops() {
	// stp x2, x3, [x1]; ldp x4, x5, [x1]; str w0, [x1, #16]; ldrsw x6, [x1, #16]; ret
	static const uint32_t kCode[] = {
		0xA9000C22, // stp x2, x3, [x1]
		0xA9401424, // ldp x4, x5, [x1]
		0xB9001020, // str w0, [x1, #16]
		0xB9801026, // ldrsw x6, [x1, #16]
		0xD65F03C0, // ret
	};
	A64Regs seed;
	fill_regs(&seed);
	seed.x[0] = 0xFFFFFFFEULL;
	uint8_t mem[32], nm[32], vm[32];
	memset(mem, 0, sizeof(mem));
	REQUIRE(diff_code(kCode, sizeof(kCode) / 4, seed, mem, sizeof(mem), nm, vm));
	REQUIRE(g_last_vm.x[6] == 0xFFFFFFFFFFFFFFFEULL);
}

static void test_adr_and_ldr_literal() {
	// Test ADR, ADRP, LDR X16 (lit), LDR X0 (lit), LDRSW (lit), LDR Q5 (lit), PRFM (lit).
	uint32_t insns[16];
	memset(insns, 0, sizeof(insns));
	insns[0] = 0x10000120; // adr x0, #36 -> insns[9]
	insns[1] = 0x90000002; // adrp x2, #0
	insns[2] = 0x580000F0; // ldr x16, #28 -> insns[9] (2 + 7 = 9)
	insns[3] = 0xAA1003E3; // mov x3, x16
	insns[4] = 0x980000E4; // ldrsw x4, #28 -> insns[11] (4 + 7 = 11)
	insns[5] = 0x9C0000E5; // ldr q5, #28 -> insns[12] (5 + 7 = 12, 16-byte aligned!)
	insns[6] = 0xD8000000; // prfm pldl1keep, #0
	insns[7] = 0xD65F03C0; // ret
	insns[8] = 0xD503201F; // nop (align insns[12] to 16B)
	insns[9] = 0x89ABCDEF;
	insns[10] = 0x01234567;
	insns[11] = 0xFFFFFF80; // -128
	insns[12] = 0x11223344;
	insns[13] = 0x55667788;
	insns[14] = 0x99AABBCC;
	insns[15] = 0xDDEEFF00;

	A64Regs seed;
	fill_regs(&seed);
	uint8_t* code_base = g_code + g_code_off;
	REQUIRE(diff_code(insns, 16, seed));
	REQUIRE(g_last_vm.x[0] == (uintptr_t)code_base + 9 * 4);
	REQUIRE(g_last_vm.x[2] == (((uintptr_t)code_base + 4) & ~0xFFFULL));
	REQUIRE(g_last_vm.x[3] == 0x0123456789ABCDEFULL);
	REQUIRE(g_last_vm.x[4] == 0xFFFFFFFFFFFFFF80ULL);
	uint32_t q5_words[4];
	memcpy(q5_words, g_last_vm.q[5], 16);
	REQUIRE(q5_words[0] == 0x11223344u && q5_words[3] == 0xDDEEFF00u);
}

static void test_branches_and_loops() {
	// Loop 5 -> 0 using CBZ, CBNZ, TBZ, B.NE, BL, RET.
	uint32_t insns[14] = {
		0xF81F0FFE, // 0: str x30, [sp, #-16]!
		0xD2800000, // 1: mov x0, #0
		0xD28000A2, // 2: mov x2, #5
		0x94000007, // 3: bl #28 -> idx 10
		0xD1000442, // 4: sub x2, x2, #1
		0xB5FFFFC2, // 5: cbnz x2, idx 3
		0x36000040, // 6: tbz w0, #0, idx 8
		0x91019000, // 7: add x0, x0, #100
		0x14000004, // 8: b idx 12
		0xD2807CE0, // 9: mov x0, #999
		0x8B020000, // 10: add x0, x0, x2
		0xD65F03C0, // 11: ret (from helper)
		0xF84107FE, // 12: ldr x30, [sp], #16
		0xD65F03C0, // 13: ret (from test)
	};
	A64Regs seed;
	fill_regs(&seed);
	REQUIRE(diff_code(insns, 14, seed));
	REQUIRE(g_last_vm.x[0] == 115); // 5+4+3+2+1 + 100
	REQUIRE(g_flow_n > 0);
}

static void test_blr_x30_and_plt_x16_x17() {
	// Test BLR X30 (critical self-overwrite case) + X16/X17 survival across consecutive instructions.
	static const uint32_t kCode[] = {
		0xF81F0FFE, // 0: str x30, [sp, #-16]!
		0x1000009E, // 1: adr x30, #16 (idx 5)
		0xD63F03C0, // 2: blr x30
		0x14000006, // 3: b #24 (idx 9)
		0xD4200000, // 4: brk #0
		0xD2824680 | 16, // 5: movz x16, #0x1234
		0xD28ACF00 | 17, // 6: movz x17, #0x5678
		0x8B110200, // 7: add x0, x16, x17
		0xD65F03C0, // 8: ret (from blr)
		0xF84107FE, // 9: ldr x30, [sp], #16
		0xD65F03C0, // 10: ret (from test)
	};
	A64Regs seed;
	fill_regs(&seed);
	REQUIRE(diff_code(kCode, sizeof(kCode) / 4, seed));
	REQUIRE(g_last_vm.x[0] == 0x1234 + 0x5678);
	bool saw_call_reg = false;
	bool saw_ret = false;
	for (int i = 0; i < g_flow_n; i++) {
		if (g_flow[i].type == JITVM_FLOW_CALL_REG)
			saw_call_reg = true;
		if (g_flow[i].type == JITVM_FLOW_RETURN)
			saw_ret = true;
	}
	REQUIRE(saw_call_reg && saw_ret);
}

static void test_callback_modify_regs_and_pc() {
	// 0: mov x0, #11
	// 1: nop (on_inst rewrites x0 and redirects pc to idx 3)
	// 2: mov x0, #22 (skipped!)
	// 3: ret
	static const uint32_t kCode[] = {
		0xD2800160, // mov x0, #11
		0xD503201F, // nop
		0xD28002C0, // mov x0, #22
		0xD65F03C0, // ret
	};
	void* code = publish(kCode, 4);
	REQUIRE(code != nullptr);

	g_modify_x0_on_inst = 1;
	g_modify_target_pc = (uintptr_t)code + 4;
	g_redirect_from_pc = (uintptr_t)code + 4;
	g_redirect_to_pc = (uintptr_t)code + 12;

	A64Regs vm;
	fill_regs(&vm);
	int rc = exec_vm(code, &vm, 0);

	g_modify_x0_on_inst = 0;
	g_redirect_from_pc = 0;
	g_redirect_to_pc = 0;

	REQUIRE(rc == 0 && !g_abort);
	REQUIRE(vm.x[0] == 0xCAFEBABE12345678ULL);
}

static void test_exit_flag_and_brk() {
	// Exit flag stops VM at stop_pc cleanly.
	static const uint32_t kExitCode[] = {
		0xD2800020, // mov x0, #1
		0xD503201F, // nop (stop here)
		0xD2800040, // mov x0, #2 (runs natively after leaving VM)
		0xD65F03C0, // ret
	};
	void* code = publish(kExitCode, 4);
	REQUIRE(code != nullptr);
	A64Regs vm;
	fill_regs(&vm);
	REQUIRE(exec_vm(code, &vm, (uintptr_t)code + 4) == 0);
	REQUIRE(!g_abort);
	REQUIRE(vm.x[0] == 2);
	REQUIRE(g_exit_cb == 0);

	// BRK triggers on_exit, which skips BRK (+4) and leaves to native.
	static const uint32_t kBrkCode[] = {
		0xD2800020, // mov x0, #1
		0xD4200000, // brk #0
		0xD2800440, // mov x0, #0x22
		0xD65F03C0, // ret
	};
	code = publish(kBrkCode, 4);
	REQUIRE(code != nullptr);
	fill_regs(&vm);
	REQUIRE(exec_vm(code, &vm, 0) == 0);
	REQUIRE(g_exit_cb == 1);
	REQUIRE(vm.x[0] == 0x22);
}

static void test_errno_preserved() {
	static const uint32_t kCode[] = {
		0xD2800020, // mov x0, #1
		0xD65F03C0, // ret
	};
	A64Regs seed;
	fill_regs(&seed);
	errno = 0x2345;
	g_seen_errno_in_cb = -1;
	g_capture_errno = 1;
	g_write_errno_in_cb = 0;
	bool ok = diff_code(kCode, 2, seed);
	g_capture_errno = 0;
	REQUIRE(ok);
	REQUIRE(errno == 0x2345);
	REQUIRE(g_seen_errno_in_cb == 0x2345);
}

static void test_simd_and_fpcr_preserved() {
	// Guest computes on q2..q5 across on_inst while callback clobbers v0,v1,v8,v15,v16,v31.
	static const uint32_t kCode[] = {
		0x4EA31C42, // orr v2.16b, v2.16b, v3.16b  (Wait: 0x4EA31C42 = ORR v2.16b, v2.16b, v3.16b? Let's use ADD v0.4s, v0.4s, v1.4s = 0x4EA18400)
		0x4EA18400, // add v0.4s, v0.4s, v1.4s
		0x4EB08508, // add v8.4s, v8.4s, v16.4s
		0x3C800020, // str q0, [x1]
		0x3C801028, // str q8, [x1, #16]
		0xD65F03C0, // ret
	};
	uint8_t mem[32], nm[32], vm[32];
	memset(mem, 0, sizeof(mem));
	A64Regs seed;
	fill_regs(&seed);
	g_clobber_simd = 1;
	bool ok = diff_code(kCode + 1, 5, seed, mem, sizeof(mem), nm, vm);
	g_clobber_simd = 0;
	REQUIRE(ok);

	// Guest modifies FPCR (e.g. setFZ bit 24 = 0x01000000); host FPCR must be restored on VM exit.
	uint64_t saved_fpcr = 0;
	__asm__ volatile("mrs %0, fpcr" : "=r"(saved_fpcr));
	static const uint32_t kFpcrCode[] = {
		0xD2A02000, // mov x0, #0x01000000
		0xD51B4400, // msr fpcr, x0
		0xD65F03C0, // ret
	};
	void* code = publish(kFpcrCode, 3);
	REQUIRE(code != nullptr);
	A64Regs vmregs;
	fill_regs(&vmregs);
	vmregs.fpcr = saved_fpcr;
	REQUIRE(exec_vm(code, &vmregs, 0) == 0);
	uint64_t after_fpcr = 0;
	__asm__ volatile("mrs %0, fpcr" : "=r"(after_fpcr));
	__asm__ volatile("msr fpcr, %0" : : "r"(saved_fpcr));
	REQUIRE(after_fpcr == saved_fpcr);
}

static void test_filter_encoding_and_live() {
	jitvm_aarch64_range_filter* filt = jitvm_aarch64_range_filter_create(0, 0, 1);
	REQUIRE(filt != nullptr);
	REQUIRE(jitvm_aarch64_range_filter_proc(filt) != 0);

	static const uint32_t kCode[] = {
		0xD2800AA0, // mov x0, #0x55
		0xD65F03C0, // ret
	};
	void* code = publish(kCode, 2);
	REQUIRE(code != nullptr);
	jitvm_aarch64_range_filter_set_range(filt, (uintptr_t)code, (uintptr_t)code + 8);
	REQUIRE(jitvm_aarch64_range_filter_start(filt) == (uintptr_t)code);
	REQUIRE(jitvm_aarch64_range_filter_end(filt) == (uintptr_t)code + 8);
	jitvm_aarch64_range_filter_set_targets(filt, jitvm_nofilter_exit(), jitvm_default_filter());

	jitvm_set_filter(jitvm_aarch64_range_filter_proc(filt));
	jitvm_set_inst_monitor(JITVM_MONITOR_ALL);
	jitvm_set_flow_monitor(JITVM_MONITOR_ALL);

	A64Regs vm;
	fill_regs(&vm);
	int rc = exec_vm(code, &vm, kNoStop);
	restore_monitor();
	jitvm_aarch64_range_filter_destroy(filt);

	REQUIRE(rc == 0 && !g_abort);
	REQUIRE(vm.x[0] == 0x55);
	REQUIRE((jitvm_get_flags() & JITVM_FLAG_MATCH) != 0);
	jitvm_clear_flags(JITVM_FLAG_MATCH);
}

static void test_compiled_guests() {
	A64Regs seed;
	fill_regs(&seed);
	seed.x[0] = 20;
	seed.x[1] = 22;
	REQUIRE(diff_fn((void*)guest_add, seed));
	REQUIRE((int)g_last_vm.x[0] == 42);

	seed.x[0] = 9;
	seed.x[1] = 2;
	REQUIRE(diff_fn((void*)guest_max, seed));
	REQUIRE((int)g_last_vm.x[0] == 9);

	seed.x[0] = 4;
	REQUIRE(diff_fn((void*)guest_nest, seed));
	REQUIRE((int)g_last_vm.x[0] == 35);

	int nbuf[4] = {1, 2, 3, 4};
	int vbuf[4] = {1, 2, 3, 4};
	A64Regs nregs = seed, vregs = seed;
	nregs.x[0] = (uintptr_t)nbuf;
	nregs.x[1] = 4;
	vregs.x[0] = (uintptr_t)vbuf;
	vregs.x[1] = 4;
	REQUIRE(exec_native((void*)guest_sum, &nregs) == 0);
	REQUIRE(exec_vm((void*)guest_sum, &vregs, 0) == 0);
	REQUIRE(!g_abort && nregs.x[0] == vregs.x[0]);
	REQUIRE((int)vregs.x[0] == 10 && vbuf[0] == 10);
}

static void test_svc_getpid() {
	// mov x8, #__NR_getpid (172 on arm64 linux); svc #0; ret
	static const uint32_t kCode[] = {
		0xD2801588, // mov x8, #172
		0xD4000001, // svc #0
		0xD65F03C0, // ret
	};
	A64Regs seed;
	fill_regs(&seed);
	REQUIRE(diff_code(kCode, 3, seed));
	REQUIRE((pid_t)g_last_vm.x[0] == getpid());
}

static void test_atomics_llsc_and_cxx() {
	// Explicit ARMv8.0 LL/SC microblock (LDAXR / ADD / STLXR / CBNZ retry).
	// Tests that on_inst monitoring does NOT livelock the exclusive monitor!
	// 0: ldaxr w2, [x1]
	// 1: add w2, w2, #7
	// 2: stlxr w3, w2, [x1]
	// 3: cbnz w3, #-12 (idx 0)
	// 4: mov w0, w2
	// 5: ret
	static const uint32_t kLlsc[] = {
		0x885FFC22, // ldaxr w2, [x1]
		0x11001C42, // add w2, w2, #7
		0x8803FC22, // stlxr w3, w2, [x1]
		0x35FFFFA3, // cbnz w3, #-12 (idx 0)
		0x2A0203E0, // mov w0, w2
		0xD65F03C0, // ret
	};
	uint8_t mem[16], nm[16], vm[16];
	memset(mem, 0, sizeof(mem));
	*(uint32_t*)mem = 10;
	A64Regs seed;
	fill_regs(&seed);
	REQUIRE(diff_code(kLlsc, 6, seed, mem, sizeof(mem), nm, vm));
	REQUIRE((uint32_t)g_last_vm.x[0] == 17);

	// C++ std::atomic (compiles to LL/SC under -march=armv8-a or LSE under -march=armv8.1-a).
	std::atomic<int> a1(100), a2(100);
	A64Regs n1 = seed, v1 = seed;
	n1.x[0] = (uintptr_t)&a1;
	n1.x[1] = 10;
	v1.x[0] = (uintptr_t)&a2;
	v1.x[1] = 10;
	REQUIRE(exec_native((void*)guest_atomic_add, &n1) == 0);
	REQUIRE(exec_vm((void*)guest_atomic_add, &v1, 0) == 0);
	REQUIRE(!g_abort && n1.x[0] == v1.x[0] && a1.load() == a2.load());

	std::atomic<int> c1(5), c2(5);
	A64Regs nc = seed, vc = seed;
	nc.x[0] = (uintptr_t)&c1;
	nc.x[1] = 5;
	nc.x[2] = 42;
	vc.x[0] = (uintptr_t)&c2;
	vc.x[1] = 5;
	vc.x[2] = 42;
	REQUIRE(exec_native((void*)guest_atomic_cas, &nc) == 0);
	REQUIRE(exec_vm((void*)guest_atomic_cas, &vc, 0) == 0);
	REQUIRE(!g_abort && nc.x[0] == vc.x[0] && c1.load() == c2.load() && c2.load() == 42);
}

static void test_libc_dynamic_calls() {
	char nbuf[64] = {};
	char vbuf[64] = {};
	A64Regs seed;
	fill_regs(&seed);
	A64Regs nr = seed, vr = seed;
	nr.x[0] = (uintptr_t)nbuf;
	nr.x[1] = sizeof(nbuf);
	nr.x[2] = 123;
	nr.x[3] = 456;
	vr.x[0] = (uintptr_t)vbuf;
	vr.x[1] = sizeof(vbuf);
	vr.x[2] = 123;
	vr.x[3] = 456;
	REQUIRE(exec_native((void*)guest_libc_work, &nr) == 0);
	REQUIRE(exec_vm((void*)guest_libc_work, &vr, 0) == 0);
	REQUIRE(!g_abort);
	REQUIRE(nr.x[0] == vr.x[0]);
	REQUIRE(strcmp(nbuf, vbuf) == 0);
}

static void* thread_worker(void* arg) {
	uintptr_t tag = (uintptr_t)arg;
	if (!jitvm_bind_thread())
		return (void*)1;
	jitvm_set_data(tag);
	if (jitvm_get_data() != tag)
		return (void*)2;
	return nullptr;
}

static void test_multithread_bind() {
	pthread_t th[4];
	for (int i = 0; i < 4; i++) {
		REQUIRE(pthread_create(&th[i], nullptr, thread_worker, (void*)(uintptr_t)(0x1000 + i * 0x100)) == 0);
	}
	for (int i = 0; i < 4; i++) {
		void* ret = nullptr;
		REQUIRE(pthread_join(th[i], &ret) == 0);
		REQUIRE(ret == nullptr);
	}
}

static void run_test(const char* name, void (*fn)(void)) {
	if (g_filter && !strstr(name, g_filter))
		return;
	g_test = name;
	int before = g_failed;
	printf("[RUN] %s\n", name);
	fflush(stdout);
	fn();
	if (g_failed == before) {
		g_passed++;
		printf("[OK]  %s\n", name);
	} else {
		printf("[FAIL] %s\n", name);
	}
	fflush(stdout);
}

int main(int argc, char** argv) {
	g_guest_stack_top = ((uintptr_t)g_guest_stack + sizeof(g_guest_stack) - 0x400) & ~(uintptr_t)15;
	if (argc > 1)
		g_filter = argv[1];

	jitvm_config bad = {};
	bad.machine = JITVM_MACHINE_X64;
	if (jitvm_init(&bad) != nullptr || jitvm_init_status() != JITVM_ERR_UNSUPPORTED_MACHINE) {
		printf("x64 init should be unsupported on aarch64\n");
		return 1;
	}

	jitvm_config cfg = {};
	cfg.machine = JITVM_MACHINE_AARCH64;
	cfg.on_inst = on_inst;
	cfg.on_flow = on_flow;
	cfg.on_exit = on_exit;
	g_enter = jitvm_init(&cfg);
	if (!g_enter) {
		printf("jitvm_init failed %d\n", jitvm_init_status());
		return 1;
	}
	g_enter_proc = (void*)g_enter;
	restore_monitor();

	run_test("context_slots", test_context_slots);
	run_test("monitor_state", test_monitor_state);
	run_test("code_space", test_code_space);
	run_test("alu_and_nzcv", test_alu_and_nzcv);
	run_test("memory_ops", test_memory_ops);
	run_test("adr_and_ldr_literal", test_adr_and_ldr_literal);
	run_test("branches_and_loops", test_branches_and_loops);
	run_test("blr_x30_and_plt_x16_x17", test_blr_x30_and_plt_x16_x17);
	run_test("callback_modify_regs_and_pc", test_callback_modify_regs_and_pc);
	run_test("exit_flag_and_brk", test_exit_flag_and_brk);
	run_test("errno_preserved", test_errno_preserved);
	run_test("simd_and_fpcr_preserved", test_simd_and_fpcr_preserved);
	run_test("filter_encoding_and_live", test_filter_encoding_and_live);
	run_test("compiled_guests", test_compiled_guests);
	run_test("svc_getpid", test_svc_getpid);
	run_test("atomics_llsc_and_cxx", test_atomics_llsc_and_cxx);
	run_test("libc_dynamic_calls", test_libc_dynamic_calls);
	run_test("multithread_bind", test_multithread_bind);

	printf("\njitvm aarch64 tests: %d passed, %d failed\n", g_passed, g_failed);
	return g_failed ? 1 : 0;
}
