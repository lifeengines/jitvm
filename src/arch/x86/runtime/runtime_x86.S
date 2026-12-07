.intel_syntax noprefix

#if defined(__APPLE__)
#define CSYM(name) _##name
#elif defined(_WIN32)
#define CSYM(name) _##name
#else
#define CSYM(name) name
#endif

#if defined(_WIN32)
#define CTX_STACK 0x264
#define CTX_TMP1 0x268
#define ERR 0x34
#define STATUS 0xBF4
#else
#define CTX_STACK 20
#define CTX_TMP1 24
#endif

.text
.globl CSYM(jitvm_link_entry)
.globl CSYM(jitvm_ensure_entry)

CSYM(jitvm_link_entry):
	mov fs:[CTX_TMP1], esp
	mov esp, fs:[CTX_STACK]
	push fs:[CTX_TMP1]
	pushfd
	pushad
	cld
#if defined(_WIN32)
	push dword ptr fs:[ERR]
	push dword ptr fs:[STATUS]
#endif
	mov ebx, esp
	sub esp, 0x210
	and esp, -16
	fxsave [esp]
	sub esp, 12
#if defined(_WIN32)
	push 0
#else
	push CTX_TMP1
#endif
	call CSYM(jitvm_op_link)
	add esp, 16
	mov fs:[CTX_TMP1], eax
	fxrstor [esp]
	mov esp, ebx
#if defined(_WIN32)
	pop dword ptr fs:[STATUS]
	pop dword ptr fs:[ERR]
#endif
	popad
	popfd
	pop esp
	jmp fs:[CTX_TMP1]

CSYM(jitvm_ensure_entry):
	pushfd
	pushad
	cld
#if defined(_WIN32)
	push dword ptr fs:[ERR]
	push dword ptr fs:[STATUS]
#endif
	mov ebx, esp
	sub esp, 0x210
	and esp, -16
	fxsave [esp]
	call CSYM(jitvm_ensure_stack)
	fxrstor [esp]
	mov esp, ebx
#if defined(_WIN32)
	pop dword ptr fs:[STATUS]
	pop dword ptr fs:[ERR]
#endif
	popad
	popfd
	ret

#if defined(__linux__) && defined(__ELF__)
.section .note.GNU-stack,"",@progbits
#endif
