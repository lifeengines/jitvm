#include "arch/aarch64/cache.hpp"

#include "platform/memory.hpp"

#include <atomic>

namespace jitvm {
namespace aarch64 {
namespace {

constexpr size_t kBranchSlots = 4096; // 12 bits: [47:36], [35:24], [23:12]
constexpr size_t kLeafSlots = 1024;   // 10 bits: [11:2]

// 32 KB root table for bits[47:36]
alignas(64) uintptr_t g_l0[kBranchSlots] = {};

uintptr_t* alloc_table(size_t count) {
	return (uintptr_t*)mem_alloc(count * sizeof(uintptr_t));
}

uintptr_t atomic_load_ptr(const uintptr_t* slot) {
	return __atomic_load_n(slot, __ATOMIC_ACQUIRE);
}

void atomic_store_ptr(uintptr_t* slot, uintptr_t val) {
	__atomic_store_n(slot, val, __ATOMIC_RELEASE);
}

}  // namespace

uintptr_t cache_root_addr() {
	return (uintptr_t)g_l0;
}

uintptr_t cache_lookup(uintptr_t guest_pc) {
	if ((guest_pc & 3u) != 0 || ((uint64_t)guest_pc >> 48) != 0)
		return 0;
	uint32_t i0 = (uint32_t)((guest_pc >> 36) & 0xFFFu);
	uint32_t i1 = (uint32_t)((guest_pc >> 24) & 0xFFFu);
	uint32_t i2 = (uint32_t)((guest_pc >> 12) & 0xFFFu);
	uint32_t i3 = (uint32_t)((guest_pc >> 2) & 0x3FFu);

	uintptr_t p1 = atomic_load_ptr(&g_l0[i0]);
	if (!p1)
		return 0;
	uintptr_t p2 = atomic_load_ptr(&((const uintptr_t*)p1)[i1]);
	if (!p2)
		return 0;
	uintptr_t p3 = atomic_load_ptr(&((const uintptr_t*)p2)[i2]);
	if (!p3)
		return 0;
	return atomic_load_ptr(&((const uintptr_t*)p3)[i3]);
}

bool cache_insert(uintptr_t guest_pc, uintptr_t stub_addr) {
	if ((guest_pc & 3u) != 0 || ((uint64_t)guest_pc >> 48) != 0 || !stub_addr)
		return false;
	uint32_t i0 = (uint32_t)((guest_pc >> 36) & 0xFFFu);
	uint32_t i1 = (uint32_t)((guest_pc >> 24) & 0xFFFu);
	uint32_t i2 = (uint32_t)((guest_pc >> 12) & 0xFFFu);
	uint32_t i3 = (uint32_t)((guest_pc >> 2) & 0x3FFu);

	uintptr_t* t1 = (uintptr_t*)g_l0[i0];
	if (!t1) {
		t1 = alloc_table(kBranchSlots);
		if (!t1)
			return false;
		atomic_store_ptr(&g_l0[i0], (uintptr_t)t1);
	}
	uintptr_t* t2 = (uintptr_t*)t1[i1];
	if (!t2) {
		t2 = alloc_table(kBranchSlots);
		if (!t2)
			return false;
		atomic_store_ptr(&t1[i1], (uintptr_t)t2);
	}
	uintptr_t* t3 = (uintptr_t*)t2[i2];
	if (!t3) {
		t3 = alloc_table(kLeafSlots);
		if (!t3)
			return false;
		atomic_store_ptr(&t2[i2], (uintptr_t)t3);
	}
	atomic_store_ptr(&t3[i3], stub_addr);
	return true;
}

}  // namespace aarch64
}  // namespace jitvm
