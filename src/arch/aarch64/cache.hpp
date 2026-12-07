#ifndef JITVM_AARCH64_CACHE_HPP
#define JITVM_AARCH64_CACHE_HPP

#include <stdint.h>

namespace jitvm {
namespace aarch64 {

uintptr_t cache_root_addr();
uintptr_t cache_lookup(uintptr_t guest_pc);
bool cache_insert(uintptr_t guest_pc, uintptr_t stub_addr);

}  // namespace aarch64
}  // namespace jitvm

#endif
