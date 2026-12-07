// AArch64 runtime stubs for jitvm.
//
// Invariant at dispatch / hook / link entry:
//   - x18 = ThreadCtx*
//   - [x18, #0x30] (tmp0) holds guest x16
//   - All other guest registers (x0..x15, x17, x19..x30, sp, nzcv, q0..q31, fpcr, fpsr) are live.
//
// Android ShadowCallStack safety:
//   Host x18 is ALWAYS restored from [ctx, #0x20] before any BL into C/C++ code,
//   and restored back to ThreadCtx* before re-entering translated stubs.

#define CTX_FLAGS     0x00
#define CTX_DATA      0x08
#define CTX_FILTER    0x10
#define CTX_PC        0x18
#define CTX_SAVED_X18 0x20
#define CTX_STACK     0x28
#define CTX_TMP0      0x30
#define CTX_TMP1      0x38
#define CTX_FLOWTYPE  0x40
#define CTX_FLOWIP    0x48
#define CTX_HOST_FPCR 0x50
#define CTX_TMP2      0x58

// Frame layout on vstack for hook_common (0x330 bytes = 816 bytes, 16B aligned):
//   0x000..0x0F7 : x0..x30  (jitvm_regs_aarch64::x[0..30])
//   0x0F8        : sp       (jitvm_regs_aarch64::sp)
//   0x100        : pc       (jitvm_regs_aarch64::pc)
//   0x108        : pstate   (jitvm_regs_aarch64::pstate)
//   0x110        : last_error + reserved (8 bytes)
//   0x118        : padding (8 bytes)
//   0x120        : fpcr (8 bytes)
//   0x128        : fpsr (8 bytes)
//   0x130..0x32F : q0..q31 (512 bytes)

#define HOOK_FRAME_SIZE 0x330
#define HOOK_OFF_SP     0x0F8
#define HOOK_OFF_PC     0x100
#define HOOK_OFF_PSTATE 0x108
#define HOOK_OFF_FPCR   0x120
#define HOOK_OFF_FPSR   0x128
#define HOOK_OFF_SIMD   0x130

// Frame layout on vstack for link_entry (0x300 bytes = 768 bytes, 16B aligned):
//   0x000..0x0DF : x0..x15, x19..x30 (28 * 8 = 224 bytes = 0xE0)
//   0x0E0        : nzcv (8 bytes)
//   0x0E8        : padding (8 bytes)
//   0x0F0        : fpcr (8 bytes)
//   0x0F8        : fpsr (8 bytes)
//   0x100..0x2FF : q0..q31 (512 bytes)

#define LINK_FRAME_SIZE 0x300
#define LINK_OFF_NZCV   0x0E0
#define LINK_OFF_FPCR   0x0F0
#define LINK_OFF_FPSR   0x0F8
#define LINK_OFF_SIMD   0x100

.data
.align 3
.globl jitvm_a64_inst_entry_ptr
.hidden jitvm_a64_inst_entry_ptr
jitvm_a64_inst_entry_ptr:
	.quad 0

.globl jitvm_a64_nofilter_ptr
.hidden jitvm_a64_nofilter_ptr
jitvm_a64_nofilter_ptr:
	.quad 0

.text
.align 2
.globl jitvm_a64_enter
.globl jitvm_a64_hook_inst
.globl jitvm_a64_hook_flow
.globl jitvm_a64_hook_exit
.globl jitvm_a64_link_entry
.globl jitvm_a64_leave

// ---------------------------------------------------------------------------
// jitvm_a64_enter: called by guest/trampoline with guest registers live.
// Saves guest state on guest stack across C helper jitvm_a64_enter_prepare(),
// binds ThreadCtx, saves host X18 & FPCR, stores guest x16 in [x18, #CTX_TMP0],
// restores guest registers, and jumps to *jitvm_a64_inst_entry_ptr.
// ---------------------------------------------------------------------------
jitvm_a64_enter:
	.long 0xD50324DF // bti jc
	sub sp, sp, #0x310
	stp x0, x1,   [sp, #0x00]
	stp x2, x3,   [sp, #0x10]
	stp x4, x5,   [sp, #0x20]
	stp x6, x7,   [sp, #0x30]
	stp x8, x9,   [sp, #0x40]
	stp x10, x11, [sp, #0x50]
	stp x12, x13, [sp, #0x60]
	stp x14, x15, [sp, #0x70]
	stp x16, x17, [sp, #0x80]
	stp x19, x20, [sp, #0x90]
	stp x21, x22, [sp, #0xA0]
	stp x23, x24, [sp, #0xB0]
	stp x25, x26, [sp, #0xC0]
	stp x27, x28, [sp, #0xD0]
	stp x29, x30, [sp, #0xE0]
	mrs x0, nzcv
	mrs x1, fpcr
	mrs x2, fpsr
	str x0, [sp, #0xF0]
	stp x1, x2, [sp, #0x100]
	stp q0, q1,   [sp, #0x110]
	stp q2, q3,   [sp, #0x130]
	stp q4, q5,   [sp, #0x150]
	stp q6, q7,   [sp, #0x170]
	stp q8, q9,   [sp, #0x190]
	stp q10, q11, [sp, #0x1B0]
	stp q12, q13, [sp, #0x1D0]
	stp q14, q15, [sp, #0x1F0]
	stp q16, q17, [sp, #0x210]
	stp q18, q19, [sp, #0x230]
	stp q20, q21, [sp, #0x250]
	stp q22, q23, [sp, #0x270]
	stp q24, q25, [sp, #0x290]
	stp q26, q27, [sp, #0x2B0]
	stp q28, q29, [sp, #0x2D0]
	stp q30, q31, [sp, #0x2F0]

	// Call C helper with host x18 intact. Returns ThreadCtx* in x0.
	bl jitvm_a64_enter_prepare
	mov x16, x0
	str x18, [x16, #CTX_SAVED_X18]
	ldr x17, [sp, #0x100]
	str x17, [x16, #CTX_HOST_FPCR]
	mov x18, x16

	// Restore SIMD, FPCR/FPSR, NZCV, GPRs; put guest x16 in [x18, #CTX_TMP0].
	ldp q0, q1,   [sp, #0x110]
	ldp q2, q3,   [sp, #0x130]
	ldp q4, q5,   [sp, #0x150]
	ldp q6, q7,   [sp, #0x170]
	ldp q8, q9,   [sp, #0x190]
	ldp q10, q11, [sp, #0x1B0]
	ldp q12, q13, [sp, #0x1D0]
	ldp q14, q15, [sp, #0x1F0]
	ldp q16, q17, [sp, #0x210]
	ldp q18, q19, [sp, #0x230]
	ldp q20, q21, [sp, #0x250]
	ldp q22, q23, [sp, #0x270]
	ldp q24, q25, [sp, #0x290]
	ldp q26, q27, [sp, #0x2B0]
	ldp q28, q29, [sp, #0x2D0]
	ldp q30, q31, [sp, #0x2F0]
	ldp x1, x2, [sp, #0x100]
	msr fpcr, x1
	msr fpsr, x2
	ldr x0, [sp, #0xF0]
	msr nzcv, x0
	ldp x0, x1,   [sp, #0x00]
	ldp x2, x3,   [sp, #0x10]
	ldp x4, x5,   [sp, #0x20]
	ldp x6, x7,   [sp, #0x30]
	ldp x8, x9,   [sp, #0x40]
	ldp x10, x11, [sp, #0x50]
	ldp x12, x13, [sp, #0x60]
	ldp x14, x15, [sp, #0x70]
	ldp x16, x17, [sp, #0x80]
	str x16, [x18, #CTX_TMP0]
	ldp x19, x20, [sp, #0x90]
	ldp x21, x22, [sp, #0xA0]
	ldp x23, x24, [sp, #0xB0]
	ldp x25, x26, [sp, #0xC0]
	ldp x27, x28, [sp, #0xD0]
	ldp x29, x30, [sp, #0xE0]
	add sp, sp, #0x310

	adrp x16, jitvm_a64_inst_entry_ptr
	ldr x16, [x16, :lo12:jitvm_a64_inst_entry_ptr]
	br x16

// ---------------------------------------------------------------------------
// Hook entry points (called via BR X16 from g_monitor_body / g_flow_body / g_exit_cb).
// Guest x16 is already saved in [x18, #CTX_TMP0].
// ---------------------------------------------------------------------------
jitvm_a64_hook_inst:
	.long 0xD50324DF // bti jc
	mov w16, #0
	b jitvm_a64_hook_common

jitvm_a64_hook_flow:
	.long 0xD50324DF // bti jc
	mov w16, #1
	b jitvm_a64_hook_common

jitvm_a64_hook_exit:
	.long 0xD50324DF // bti jc
	mov w16, #2

jitvm_a64_hook_common:
	// Save guest x17 and guest sp without touching NZCV.
	str x17, [x18, #CTX_TMP1]
	mov x17, sp
	str x17, [x18, #CTX_TMP2]

	// Switch to private vstack.
	ldr x17, [x18, #CTX_STACK]
	mov sp, x17
	sub sp, sp, #HOOK_FRAME_SIZE

	// Save GPRs into jitvm_regs_aarch64 image at [sp + 0].
	stp x0, x1,   [sp, #0x00]
	stp x2, x3,   [sp, #0x10]
	stp x4, x5,   [sp, #0x20]
	stp x6, x7,   [sp, #0x30]
	stp x8, x9,   [sp, #0x40]
	stp x10, x11, [sp, #0x50]
	stp x12, x13, [sp, #0x60]
	stp x14, x15, [sp, #0x70]
	ldr x0, [x18, #CTX_TMP0]      // guest x16
	ldr x1, [x18, #CTX_TMP1]      // guest x17
	stp x0, x1,   [sp, #0x80]
	ldr x0, [x18, #CTX_SAVED_X18] // saved host x18
	stp x0, x19,  [sp, #0x90]
	stp x20, x21, [sp, #0xA0]
	stp x22, x23, [sp, #0xB0]
	stp x24, x25, [sp, #0xC0]
	stp x26, x27, [sp, #0xD0]
	stp x28, x29, [sp, #0xE0]
	str x30,      [sp, #0xF0]
	ldr x0, [x18, #CTX_TMP2]      // guest sp
	str x0, [sp, #HOOK_OFF_SP]
	ldr x0, [x18, #CTX_PC]
	str x0, [sp, #HOOK_OFF_PC]
	mrs x0, nzcv
	str x0, [sp, #HOOK_OFF_PSTATE]
	str xzr, [sp, #0x110]         // zero last_error + reserved

	// Save FPCR, FPSR, Q0..Q31.
	mrs x0, fpcr
	mrs x1, fpsr
	str x0, [sp, #HOOK_OFF_FPCR]
	str x1, [sp, #HOOK_OFF_FPSR]
	stp q0, q1,   [sp, #HOOK_OFF_SIMD + 0x000]
	stp q2, q3,   [sp, #HOOK_OFF_SIMD + 0x020]
	stp q4, q5,   [sp, #HOOK_OFF_SIMD + 0x040]
	stp q6, q7,   [sp, #HOOK_OFF_SIMD + 0x060]
	stp q8, q9,   [sp, #HOOK_OFF_SIMD + 0x080]
	stp q10, q11, [sp, #HOOK_OFF_SIMD + 0x0A0]
	stp q12, q13, [sp, #HOOK_OFF_SIMD + 0x0C0]
	stp q14, q15, [sp, #HOOK_OFF_SIMD + 0x0E0]
	stp q16, q17, [sp, #HOOK_OFF_SIMD + 0x100]
	stp q18, q19, [sp, #HOOK_OFF_SIMD + 0x120]
	stp q20, q21, [sp, #HOOK_OFF_SIMD + 0x140]
	stp q22, q23, [sp, #HOOK_OFF_SIMD + 0x160]
	stp q24, q25, [sp, #HOOK_OFF_SIMD + 0x180]
	stp q26, q27, [sp, #HOOK_OFF_SIMD + 0x1A0]
	stp q28, q29, [sp, #HOOK_OFF_SIMD + 0x1C0]
	stp q30, q31, [sp, #HOOK_OFF_SIMD + 0x1E0]

	// Preserve ThreadCtx* in callee-saved x20, kind in callee-saved w21,
	// and restore host x18 for Android SCS before calling C++.
	mov x20, x18
	mov w21, w16
	mov x0, sp
	mov w1, w16
	ldr x18, [x20, #CTX_SAVED_X18]
	bl jitvm_a64_hook
	mov x18, x20

	// Write back modified image->pc, sp, x16, x17 to ThreadCtx.
	ldr x0, [sp, #HOOK_OFF_PC]
	str x0, [x18, #CTX_PC]
	ldr x0, [sp, #HOOK_OFF_SP]
	str x0, [x18, #CTX_TMP2]
	ldp x0, x1, [sp, #0x80]
	str x0, [x18, #CTX_TMP0]
	str x1, [x18, #CTX_TMP1]

	// Decide exit (kind == 2 or JITVM_FLAG_EXIT set) before restoring NZCV.
	cmp w21, #2
	b.eq .Lhook_want_exit
	ldr x0, [x18, #CTX_FLAGS]
	tst x0, #1
	b.eq .Lhook_no_exit
	and x0, x0, #~1
	str x0, [x18, #CTX_FLAGS]
.Lhook_want_exit:
	mov w21, #1
	b .Lhook_restore
.Lhook_no_exit:
	mov w21, #0

.Lhook_restore:
	// Restore SIMD, FPCR, FPSR.
	ldp q0, q1,   [sp, #HOOK_OFF_SIMD + 0x000]
	ldp q2, q3,   [sp, #HOOK_OFF_SIMD + 0x020]
	ldp q4, q5,   [sp, #HOOK_OFF_SIMD + 0x040]
	ldp q6, q7,   [sp, #HOOK_OFF_SIMD + 0x060]
	ldp q8, q9,   [sp, #HOOK_OFF_SIMD + 0x080]
	ldp q10, q11, [sp, #HOOK_OFF_SIMD + 0x0A0]
	ldp q12, q13, [sp, #HOOK_OFF_SIMD + 0x0C0]
	ldp q14, q15, [sp, #HOOK_OFF_SIMD + 0x0E0]
	ldp q16, q17, [sp, #HOOK_OFF_SIMD + 0x100]
	ldp q18, q19, [sp, #HOOK_OFF_SIMD + 0x120]
	ldp q20, q21, [sp, #HOOK_OFF_SIMD + 0x140]
	ldp q22, q23, [sp, #HOOK_OFF_SIMD + 0x160]
	ldp q24, q25, [sp, #HOOK_OFF_SIMD + 0x180]
	ldp q26, q27, [sp, #HOOK_OFF_SIMD + 0x1A0]
	ldp q28, q29, [sp, #HOOK_OFF_SIMD + 0x1C0]
	ldp q30, q31, [sp, #HOOK_OFF_SIMD + 0x1E0]
	ldr x0, [sp, #HOOK_OFF_FPCR]
	ldr x1, [sp, #HOOK_OFF_FPSR]
	msr fpcr, x0
	msr fpsr, x1

	// Restore NZCV from image->pstate (callback may have changed it).
	ldr x0, [sp, #HOOK_OFF_PSTATE]
	msr nzcv, x0

	// x16 is scratch here (guest x16 lives in [x18, #CTX_TMP0]).
	mov w16, w21

	// Restore GPRs x0..x15, x19..x30.
	ldp x0, x1,   [sp, #0x00]
	ldp x2, x3,   [sp, #0x10]
	ldp x4, x5,   [sp, #0x20]
	ldp x6, x7,   [sp, #0x30]
	ldp x8, x9,   [sp, #0x40]
	ldp x10, x11, [sp, #0x50]
	ldp x12, x13, [sp, #0x60]
	ldp x14, x15, [sp, #0x70]
	ldr x19,      [sp, #0x98]
	ldp x20, x21, [sp, #0xA0]
	ldp x22, x23, [sp, #0xB0]
	ldp x24, x25, [sp, #0xC0]
	ldp x26, x27, [sp, #0xD0]
	ldp x28, x29, [sp, #0xE0]
	ldr x30,      [sp, #0xF0]

	// Restore guest sp and guest x17 without clobbering NZCV.
	ldr x17, [x18, #CTX_TMP2]
	mov sp, x17
	ldr x17, [x18, #CTX_TMP1]

	// TBNZ does not modify NZCV.
	tbnz w16, #0, jitvm_a64_leave

	adrp x16, jitvm_a64_nofilter_ptr
	ldr x16, [x16, :lo12:jitvm_a64_nofilter_ptr]
	br x16

// ---------------------------------------------------------------------------
// jitvm_a64_link_entry: cache miss entry from g_nofilter.
// Guest x16 is in [x18, #CTX_TMP0]; all other guest regs + NZCV are live.
// ---------------------------------------------------------------------------
jitvm_a64_link_entry:
	.long 0xD50324DF // bti jc
	str x17, [x18, #CTX_TMP1]
	mov x17, sp
	str x17, [x18, #CTX_TMP2]

	ldr x17, [x18, #CTX_STACK]
	mov sp, x17
	sub sp, sp, #LINK_FRAME_SIZE

	stp x0, x1,   [sp, #0x00]
	stp x2, x3,   [sp, #0x10]
	stp x4, x5,   [sp, #0x20]
	stp x6, x7,   [sp, #0x30]
	stp x8, x9,   [sp, #0x40]
	stp x10, x11, [sp, #0x50]
	stp x12, x13, [sp, #0x60]
	stp x14, x15, [sp, #0x70]
	stp x19, x20, [sp, #0x80]
	stp x21, x22, [sp, #0x90]
	stp x23, x24, [sp, #0xA0]
	stp x25, x26, [sp, #0xB0]
	stp x27, x28, [sp, #0xC0]
	stp x29, x30, [sp, #0xD0]
	mrs x0, nzcv
	str x0, [sp, #LINK_OFF_NZCV]
	mrs x0, fpcr
	mrs x1, fpsr
	str x0, [sp, #LINK_OFF_FPCR]
	str x1, [sp, #LINK_OFF_FPSR]
	stp q0, q1,   [sp, #LINK_OFF_SIMD + 0x000]
	stp q2, q3,   [sp, #LINK_OFF_SIMD + 0x020]
	stp q4, q5,   [sp, #LINK_OFF_SIMD + 0x040]
	stp q6, q7,   [sp, #LINK_OFF_SIMD + 0x060]
	stp q8, q9,   [sp, #LINK_OFF_SIMD + 0x080]
	stp q10, q11, [sp, #LINK_OFF_SIMD + 0x0A0]
	stp q12, q13, [sp, #LINK_OFF_SIMD + 0x0C0]
	stp q14, q15, [sp, #LINK_OFF_SIMD + 0x0E0]
	stp q16, q17, [sp, #LINK_OFF_SIMD + 0x100]
	stp q18, q19, [sp, #LINK_OFF_SIMD + 0x120]
	stp q20, q21, [sp, #LINK_OFF_SIMD + 0x140]
	stp q22, q23, [sp, #LINK_OFF_SIMD + 0x160]
	stp q24, q25, [sp, #LINK_OFF_SIMD + 0x180]
	stp q26, q27, [sp, #LINK_OFF_SIMD + 0x1A0]
	stp q28, q29, [sp, #LINK_OFF_SIMD + 0x1C0]
	stp q30, q31, [sp, #LINK_OFF_SIMD + 0x1E0]

	// Call C++ translator with host x18 intact.
	mov x20, x18
	ldr x18, [x20, #CTX_SAVED_X18]
	bl jitvm_a64_op_link
	mov x18, x20
	mov x16, x0 // stub_addr returned in x0 -> keep in x16

	ldp q0, q1,   [sp, #LINK_OFF_SIMD + 0x000]
	ldp q2, q3,   [sp, #LINK_OFF_SIMD + 0x020]
	ldp q4, q5,   [sp, #LINK_OFF_SIMD + 0x040]
	ldp q6, q7,   [sp, #LINK_OFF_SIMD + 0x060]
	ldp q8, q9,   [sp, #LINK_OFF_SIMD + 0x080]
	ldp q10, q11, [sp, #LINK_OFF_SIMD + 0x0A0]
	ldp q12, q13, [sp, #LINK_OFF_SIMD + 0x0C0]
	ldp q14, q15, [sp, #LINK_OFF_SIMD + 0x0E0]
	ldp q16, q17, [sp, #LINK_OFF_SIMD + 0x100]
	ldp q18, q19, [sp, #LINK_OFF_SIMD + 0x120]
	ldp q20, q21, [sp, #LINK_OFF_SIMD + 0x140]
	ldp q22, q23, [sp, #LINK_OFF_SIMD + 0x160]
	ldp q24, q25, [sp, #LINK_OFF_SIMD + 0x180]
	ldp q26, q27, [sp, #LINK_OFF_SIMD + 0x1A0]
	ldp q28, q29, [sp, #LINK_OFF_SIMD + 0x1C0]
	ldp q30, q31, [sp, #LINK_OFF_SIMD + 0x1E0]
	ldr x0, [sp, #LINK_OFF_FPCR]
	ldr x1, [sp, #LINK_OFF_FPSR]
	msr fpcr, x0
	msr fpsr, x1
	ldr x0, [sp, #LINK_OFF_NZCV]
	msr nzcv, x0

	ldp x0, x1,   [sp, #0x00]
	ldp x2, x3,   [sp, #0x10]
	ldp x4, x5,   [sp, #0x20]
	ldp x6, x7,   [sp, #0x30]
	ldp x8, x9,   [sp, #0x40]
	ldp x10, x11, [sp, #0x50]
	ldp x12, x13, [sp, #0x60]
	ldp x14, x15, [sp, #0x70]
	ldp x19, x20, [sp, #0x80]
	ldp x21, x22, [sp, #0x90]
	ldp x23, x24, [sp, #0xA0]
	ldp x25, x26, [sp, #0xB0]
	ldp x27, x28, [sp, #0xC0]
	ldp x29, x30, [sp, #0xD0]

	ldr x17, [x18, #CTX_TMP2]
	mov sp, x17
	ldr x17, [x18, #CTX_TMP1]
	br x16

// ---------------------------------------------------------------------------
// jitvm_a64_leave: exit VM back to native execution at [x18, #CTX_PC].
// Restores host FPCR and host X18; enters native target via BR X16.
// ---------------------------------------------------------------------------
jitvm_a64_leave:
	.long 0xD50324DF // bti jc
	ldr x16, [x18, #CTX_HOST_FPCR]
	msr fpcr, x16
	ldr x16, [x18, #CTX_PC]
	ldr x18, [x18, #CTX_SAVED_X18]
	br x16

#if defined(__linux__) && defined(__ELF__)
.section .note.GNU-stack,"",@progbits
// Advertise BTI + PAC support in ELF GNU property note when hardware BTI is active.
.section .note.gnu.property,"a",@note
.p2align 3
	.long 4                 // namesz
	.long 16                // descsz
	.long 5                 // NT_GNU_PROPERTY_TYPE_0
	.asciz "GNU"
	.long 0xc0000000        // GNU_PROPERTY_AARCH64_FEATURE_1_AND
	.long 4                 // pr_datasz
	.long 3                 // GNU_PROPERTY_AARCH64_FEATURE_1_BTI | PAC
	.long 0                 // padding
#endif
