#include "platform/thread_ctx.hpp"
#include "platform/memory.hpp"

#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#else
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <asm/prctl.h>
#endif
#if defined(__i386__)
#include <asm/ldt.h>
#endif
#endif
#endif

namespace jitvm {
namespace {

uint32_t ctx_base() {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return 0xF88;
#elif defined(_WIN32)
	return 0x250;
#else
	return 0;
#endif
}

#if defined(_WIN32)
uint32_t status_off() {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return 0x1250;
#elif defined(_WIN32)
	return 0xBF4;
#else
	return 0;
#endif
}

#endif

#if defined(_WIN32)
struct ThreadSlot {
	int ready;
	uint16_t fcw;
};

DWORD g_fls = FLS_OUT_OF_INDEXES;

void WINAPI release_slot(void* data) {
	mem_free(data);
}

DWORD slot_index() {
	DWORD index = (DWORD)InterlockedCompareExchange(
		reinterpret_cast<volatile LONG*>(&g_fls), (LONG)FLS_OUT_OF_INDEXES, (LONG)FLS_OUT_OF_INDEXES);
	if (index != FLS_OUT_OF_INDEXES)
		return index;
	DWORD created = FlsAlloc(release_slot);
	if (created == FLS_OUT_OF_INDEXES)
		return FLS_OUT_OF_INDEXES;
	DWORD prior = (DWORD)InterlockedCompareExchange(
		reinterpret_cast<volatile LONG*>(&g_fls), (LONG)created, (LONG)FLS_OUT_OF_INDEXES);
	if (prior != FLS_OUT_OF_INDEXES) {
		FlsFree(created);
		return prior;
	}
	return created;
}

ThreadSlot* thread_slot() {
	DWORD index = slot_index();
	if (index == FLS_OUT_OF_INDEXES)
		return nullptr;
	ThreadSlot* slot = (ThreadSlot*)FlsGetValue(index);
	if (slot)
		return slot;
	slot = static_cast<ThreadSlot*>(mem_alloc(sizeof(ThreadSlot)));
	if (!slot)
		return nullptr;
	if (!FlsSetValue(index, slot)) {
		mem_free(slot);
		return nullptr;
	}
	return slot;
}
#else
struct PosixThreadSlot {
	uint8_t* block;
	int ready;
	uint16_t fcw;
};

pthread_key_t g_key;
pthread_once_t g_key_once = PTHREAD_ONCE_INIT;

void release_posix_slot(void* data) {
	PosixThreadSlot* slot = (PosixThreadSlot*)data;
	if (!slot)
		return;
	free(slot->block);
	free(slot);
}

void init_posix_key() {
	pthread_key_create(&g_key, release_posix_slot);
}

PosixThreadSlot* posix_slot() {
	pthread_once(&g_key_once, init_posix_key);
	PosixThreadSlot* slot = (PosixThreadSlot*)pthread_getspecific(g_key);
	if (slot)
		return slot;
	slot = (PosixThreadSlot*)calloc(1, sizeof(PosixThreadSlot));
	if (!slot)
		return nullptr;
	slot->block = (uint8_t*)calloc(1, 4096);
	if (!slot->block) {
		free(slot);
		return nullptr;
	}
	if (pthread_setspecific(g_key, slot) != 0) {
		free(slot->block);
		free(slot);
		return nullptr;
	}
	return slot;
}
#endif

}  // namespace

int thread_bind() {
#if defined(_WIN32)
	ThreadSlot* slot = thread_slot();
	if (!slot)
		return 0;
	if (slot->ready)
		return 1;
	uint32_t base = ctx_base();
	uint32_t step = (uint32_t)sizeof(void*);
	for (uint32_t i = 0; i < 10; i++)
		thread_store(base + i * step, 0);
	slot->ready = 1;
	return 1;
#elif defined(__x86_64__)
	PosixThreadSlot* slot = posix_slot();
	if (!slot || !slot->block)
		return 0;
	if (slot->ready)
		return 1;
	uint8_t* base = slot->block;
#if defined(__linux__)
	if (syscall(SYS_arch_prctl, ARCH_SET_GS, base) != 0)
		return 0;
	slot->ready = 1;
	return 1;
#elif defined(__APPLE__)
	__asm__ volatile("wrfsbase %0" :: "r"(base));
	slot->ready = 1;
	return 1;
#else
	(void)base;
	return 0;
#endif
#elif defined(__i386__) && defined(__linux__)
	PosixThreadSlot* slot = posix_slot();
	if (!slot || !slot->block)
		return 0;
	if (slot->ready)
		return 1;
	uint8_t* base = slot->block;
	struct user_desc desc;
	memset(&desc, 0, sizeof(desc));
	desc.entry_number = (unsigned int)-1;
	desc.base_addr = (unsigned int)(uintptr_t)base;
	desc.limit = 1;
	desc.seg_32bit = 1;
	desc.contents = 0;
	desc.read_exec_only = 0;
	desc.limit_in_pages = 1;
	desc.seg_not_present = 0;
	desc.useable = 1;
	if (syscall(SYS_set_thread_area, &desc) != 0)
		return 0;
	unsigned short sel = (unsigned short)((desc.entry_number << 3) | 3);
	__asm__ volatile("mov %0, %%fs" :: "r"(sel));
	slot->ready = 1;
	return 1;
#elif defined(__aarch64__)
	PosixThreadSlot* slot = posix_slot();
	if (!slot || !slot->block)
		return 0;
	slot->ready = 1;
	return 1;
#else
	return 0;
#endif
}

void* thread_ctx_block() {
#if defined(_WIN32)
	return nullptr;
#else
	PosixThreadSlot* slot = posix_slot();
	if (!slot || !slot->block)
		return nullptr;
	slot->ready = 1;
	return slot->block;
#endif
}

uint16_t* thread_host_fcw() {
#if defined(_WIN32)
	ThreadSlot* slot = thread_slot();
	if (!slot) {
		static uint16_t fallback = 0;
		return &fallback;
	}
	return &slot->fcw;
#else
	PosixThreadSlot* slot = posix_slot();
	if (!slot) {
		static uint16_t fallback = 0;
		return &fallback;
	}
	return &slot->fcw;
#endif
}

uintptr_t thread_load(uint32_t offset) {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return (uintptr_t)__readgsqword(offset);
#elif defined(_WIN32)
	return (uintptr_t)__readfsdword(offset);
#elif defined(__x86_64__) && defined(__APPLE__)
	uintptr_t value = 0;
	uintptr_t addr = offset;
	__asm__ volatile("movq %%fs:(%1), %0" : "=r"(value) : "r"(addr));
	return value;
#elif defined(__x86_64__)
	uintptr_t value = 0;
	uintptr_t addr = offset;
	__asm__ volatile("movq %%gs:(%1), %0" : "=r"(value) : "r"(addr));
	return value;
#elif defined(__i386__)
	uintptr_t value = 0;
	uintptr_t addr = offset;
	__asm__ volatile("movl %%fs:(%1), %0" : "=r"(value) : "r"(addr));
	return value;
#elif defined(__aarch64__)
	PosixThreadSlot* slot = posix_slot();
	if (!slot || !slot->block || offset + sizeof(uintptr_t) > 4096)
		return 0;
	uintptr_t value = 0;
	memcpy(&value, slot->block + offset, sizeof(value));
	return value;
#else
	(void)offset;
	return 0;
#endif
}

void thread_store(uint32_t offset, uintptr_t value) {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	__writegsqword(offset, (unsigned __int64)value);
#elif defined(_WIN32)
	__writefsdword(offset, (unsigned long)value);
#elif defined(__x86_64__) && defined(__APPLE__)
	uintptr_t addr = offset;
	__asm__ volatile("movq %0, %%fs:(%1)" :: "r"(value), "r"(addr));
#elif defined(__x86_64__)
	uintptr_t addr = offset;
	__asm__ volatile("movq %0, %%gs:(%1)" :: "r"(value), "r"(addr));
#elif defined(__i386__)
	uintptr_t addr = offset;
	__asm__ volatile("movl %0, %%fs:(%1)" :: "r"(value), "r"(addr));
#elif defined(__aarch64__)
	PosixThreadSlot* slot = posix_slot();
	if (!slot || !slot->block || offset + sizeof(uintptr_t) > 4096)
		return;
	memcpy(slot->block + offset, &value, sizeof(value));
#else
	(void)offset;
	(void)value;
#endif
}

void thread_or_flags(uintptr_t flags) {
	uint32_t off = ctx_base();
	thread_store(off, thread_load(off) | flags);
}

void thread_and_flags(uintptr_t mask) {
	uint32_t off = ctx_base();
	thread_store(off, thread_load(off) & mask);
}

uint32_t host_error() {
#if defined(_WIN32)
	return GetLastError();
#else
	return (uint32_t)errno;
#endif
}

void host_set_error(uint32_t value) {
#if defined(_WIN32)
	SetLastError(value);
#else
	errno = (int)value;
#endif
}

uint32_t host_status() {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return __readgsdword(status_off());
#elif defined(_WIN32)
	return __readfsdword(status_off());
#else
	return 0;
#endif
}

void host_set_status(uint32_t value) {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	__writegsdword(status_off(), value);
#elif defined(_WIN32)
	__writefsdword(status_off(), value);
#else
	(void)value;
#endif
}

}  // namespace jitvm
