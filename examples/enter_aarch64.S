// AArch64 example entry for examples/guest_demo.cpp.
// DemoRegs layout:
//   0x000..0x0F7 : x[0..30]
//   0x0F8        : nzcv

.text
.align 2
.globl demo_run_vm
.globl demo_vm_resume

demo_run_vm:
	.long 0xD50324DF // bti jc
	sub sp, sp, #0x70
	stp x19, x20, [sp, #0x00]
	stp x21, x22, [sp, #0x10]
	stp x23, x24, [sp, #0x20]
	stp x25, x26, [sp, #0x30]
	stp x27, x28, [sp, #0x40]
	stp x29, x30, [sp, #0x50]
	str x18,      [sp, #0x60]

	mov x0, sp
	adrp x1, demo_saved_rsp
	str x0, [x1, :lo12:demo_saved_rsp]

	adrp x0, demo_stack_top
	ldr x0, [x0, :lo12:demo_stack_top]
	mov sp, x0

	adrp x17, demo_regs_ptr
	ldr x17, [x17, :lo12:demo_regs_ptr]
	ldr x0, [x17, #0xF8]
	msr nzcv, x0
	ldp x0, x1, [x17, #0x00]
	ldp x2, x3, [x17, #0x10]
	ldp x4, x5, [x17, #0x20]
	ldp x6, x7, [x17, #0x30]

	adrp x30, demo_vm_resume
	add x30, x30, :lo12:demo_vm_resume
	adrp x17, demo_enter_proc
	ldr x17, [x17, :lo12:demo_enter_proc]
	br x17

demo_vm_resume:
	.long 0xD50324DF // bti jc
	adrp x17, demo_regs_ptr
	ldr x17, [x17, :lo12:demo_regs_ptr]
	stp x0, x1, [x17, #0x00]
	mrs x0, nzcv
	str x0, [x17, #0xF8]

	adrp x0, demo_saved_rsp
	ldr x0, [x0, :lo12:demo_saved_rsp]
	mov sp, x0

	ldr x18,      [sp, #0x60]
	ldp x29, x30, [sp, #0x50]
	ldp x27, x28, [sp, #0x40]
	ldp x25, x26, [sp, #0x30]
	ldp x23, x24, [sp, #0x20]
	ldp x21, x22, [sp, #0x10]
	ldp x19, x20, [sp, #0x00]
	add sp, sp, #0x70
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
