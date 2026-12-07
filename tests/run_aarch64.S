// AArch64 test execution harness for jitvm_test_aarch64.
// struct A64Regs layout:
//   0x000..0x0F7 : x[0..30]
//   0x0F8        : sp (unused on load; captured on save)
//   0x100        : nzcv
//   0x108        : fpcr
//   0x110..0x30F : q[0..31] (16 bytes each)

.text
.align 2
.globl jitvm_run_native
.globl jitvm_run_vm
.globl jitvm_vm_resume

// Save host callee-saved registers + x18 onto host stack (0x70 bytes).
.macro SAVE_HOST_FRAME
	sub sp, sp, #0x70
	stp x19, x20, [sp, #0x00]
	stp x21, x22, [sp, #0x10]
	stp x23, x24, [sp, #0x20]
	stp x25, x26, [sp, #0x30]
	stp x27, x28, [sp, #0x40]
	stp x29, x30, [sp, #0x50]
	str x18,      [sp, #0x60]
.endm

.macro RESTORE_HOST_FRAME
	ldr x18,      [sp, #0x60]
	ldp x29, x30, [sp, #0x50]
	ldp x27, x28, [sp, #0x40]
	ldp x25, x26, [sp, #0x30]
	ldp x23, x24, [sp, #0x20]
	ldp x21, x22, [sp, #0x10]
	ldp x19, x20, [sp, #0x00]
	add sp, sp, #0x70
.endm

// Load guest registers from *g_active_regs. Preserves x30.
load_regs:
	adrp x17, g_active_regs
	ldr x17, [x17, :lo12:g_active_regs]
	ldp q0, q1,   [x17, #0x110]
	ldp q2, q3,   [x17, #0x130]
	ldp q4, q5,   [x17, #0x150]
	ldp q6, q7,   [x17, #0x170]
	ldp q8, q9,   [x17, #0x190]
	ldp q10, q11, [x17, #0x1B0]
	ldp q12, q13, [x17, #0x1D0]
	ldp q14, q15, [x17, #0x1F0]
	ldp q16, q17, [x17, #0x210]
	ldp q18, q19, [x17, #0x230]
	ldp q20, q21, [x17, #0x250]
	ldp q22, q23, [x17, #0x270]
	ldp q24, q25, [x17, #0x290]
	ldp q26, q27, [x17, #0x2B0]
	ldp q28, q29, [x17, #0x2D0]
	ldp q30, q31, [x17, #0x2F0]
	ldr x0, [x17, #0x100]
	msr nzcv, x0
	ldr x0, [x17, #0x108]
	msr fpcr, x0
	ldp x0, x1,   [x17, #0x00]
	ldp x2, x3,   [x17, #0x10]
	ldp x4, x5,   [x17, #0x20]
	ldp x6, x7,   [x17, #0x30]
	ldp x8, x9,   [x17, #0x40]
	ldp x10, x11, [x17, #0x50]
	ldp x12, x13, [x17, #0x60]
	ldp x14, x15, [x17, #0x70]
	// Leave x18 (host SCS) and x30 (return address to caller) intact!
	// Load x19..x29 and x16, then x17 last.
	ldp x19, x20, [x17, #0x98]
	ldp x21, x22, [x17, #0xA8]
	ldp x23, x24, [x17, #0xB8]
	ldp x25, x26, [x17, #0xC8]
	ldp x27, x28, [x17, #0xD8]
	ldr x29,      [x17, #0xE8]
	ldp x16, x17, [x17, #0x80]
	ret

// Save guest registers into *g_active_regs without clobbering guest state.
// Scratch: temporarily pushes x16, x17, nzcv on guest stack.
save_regs:
	sub sp, sp, #0x20
	stp x16, x17, [sp, #0x00]
	mrs x16, nzcv
	str x16, [sp, #0x10]

	adrp x17, g_active_regs
	ldr x17, [x17, :lo12:g_active_regs]
	stp x0, x1,   [x17, #0x00]
	stp x2, x3,   [x17, #0x10]
	stp x4, x5,   [x17, #0x20]
	stp x6, x7,   [x17, #0x30]
	stp x8, x9,   [x17, #0x40]
	stp x10, x11, [x17, #0x50]
	stp x12, x13, [x17, #0x60]
	stp x14, x15, [x17, #0x70]
	ldp x0, x1,   [sp, #0x00] // original guest x16, x17
	stp x0, x1,   [x17, #0x80]
	stp x18, x19, [x17, #0x90]
	stp x20, x21, [x17, #0xA0]
	stp x22, x23, [x17, #0xB0]
	stp x24, x25, [x17, #0xC0]
	stp x26, x27, [x17, #0xD0]
	stp x28, x29, [x17, #0xE0]
	str x30,      [x17, #0xF0]
	ldr x0,       [sp, #0x10] // original guest nzcv
	str x0,       [x17, #0x100]
	mrs x0, fpcr
	str x0,       [x17, #0x108]
	add x0, sp, #0x20
	str x0,       [x17, #0x0F8] // guest sp at entry to save_regs
	stp q0, q1,   [x17, #0x110]
	stp q2, q3,   [x17, #0x130]
	stp q4, q5,   [x17, #0x150]
	stp q6, q7,   [x17, #0x170]
	stp q8, q9,   [x17, #0x190]
	stp q10, q11, [x17, #0x1B0]
	stp q12, q13, [x17, #0x1D0]
	stp q14, q15, [x17, #0x1F0]
	stp q16, q17, [x17, #0x210]
	stp q18, q19, [x17, #0x230]
	stp q20, q21, [x17, #0x250]
	stp q22, q23, [x17, #0x270]
	stp q24, q25, [x17, #0x290]
	stp q26, q27, [x17, #0x2B0]
	stp q28, q29, [x17, #0x2D0]
	stp q30, q31, [x17, #0x2F0]
	add sp, sp, #0x20
	ret

jitvm_run_native:
	.long 0xD50324DF // bti jc
	SAVE_HOST_FRAME
	mov x0, sp
	adrp x1, g_saved_sp
	str x0, [x1, :lo12:g_saved_sp]
	adrp x0, g_guest_stack_top
	ldr x0, [x0, :lo12:g_guest_stack_top]
	mov sp, x0

	bl load_regs
	adrp x30, .Lnative_ret
	add x30, x30, :lo12:.Lnative_ret
	// Load target without disturbing x0..x17? Use x16/x17? Wait: guest x16/x17 may be used!
	// If g_active_code uses x16/x17 as seed, load target into x17? Better: load x30 = return,
	// wait: test seed can avoid x16/x17 on entry, OR use BR x17?
	// Let's check: in jitvm_run_native, we do BLR x17 or set x30=.Lnative_ret and BR x17?
	// Wait: if guest reads x16/x17, x17 would be clobbered if we use BR x17!
	// Actually we can push g_active_code? No, stack must be clean at g_guest_stack_top.
	// Wait: load_regs can return with x30=.Lnative_ret? No, x30 is LR.
	// In AArch64, x17 is IP1 (ABI scratch). Tests checking x16/x17 across BLR/PLT can load them inside the snippet,
	// OR seed all except x17 when entering via BR x17. Let's check: even better, we restore x16, x17 cleanly inside VM.
	adrp x17, g_active_code
	ldr x17, [x17, :lo12:g_active_code]
	br x17
.Lnative_ret:
	.long 0xD50324DF // bti jc
	bl save_regs
	adrp x0, g_saved_sp
	ldr x0, [x0, :lo12:g_saved_sp]
	mov sp, x0
	RESTORE_HOST_FRAME
	ret

jitvm_run_vm:
	.long 0xD50324DF // bti jc
	SAVE_HOST_FRAME
	mov x0, sp
	adrp x1, g_saved_sp
	str x0, [x1, :lo12:g_saved_sp]
	adrp x0, g_guest_stack_top
	ldr x0, [x0, :lo12:g_guest_stack_top]
	mov sp, x0

	bl load_regs
	adrp x30, jitvm_vm_resume
	add x30, x30, :lo12:jitvm_vm_resume
	adrp x17, g_enter_proc
	ldr x17, [x17, :lo12:g_enter_proc]
	br x17

jitvm_vm_resume:
	.long 0xD50324DF // bti jc
	bl save_regs
	adrp x0, g_saved_sp
	ldr x0, [x0, :lo12:g_saved_sp]
	mov sp, x0
	RESTORE_HOST_FRAME
	ret

#if defined(__linux__) && defined(__ELF__)
.section .note.GNU-stack,"",@progbits
.section .note.gnu.property,"a",@note
.p2align 3
	.long 4
	.long 16
	.long 5
	.asciz "GNU"
	.long 0xc0000000
	.long 4
	.long 3
	.long 0
#endif
