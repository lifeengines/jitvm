#ifndef JITVM_AARCH64_INTERNAL_HPP
#define JITVM_AARCH64_INTERNAL_HPP

#include "arch/aarch64/codec.hpp"
#include "arch/aarch64/layout.hpp"

#include <jitvm/jitvm.h>

#include <stdint.h>

namespace jitvm {
namespace aarch64 {

A64Buf begin_code(uint32_t cap);
void finish_code(A64Buf& buf);
void abandon_code(A64Buf& buf);

uintptr_t inst_entry_proc();
uintptr_t flow_entry_proc();
uintptr_t dispatch_target(bool flow);
uintptr_t tail4_proc();
uintptr_t tail4_x16_saved_proc();
uintptr_t exit_callback_proc();
uintptr_t error_proc();
uintptr_t monitor_body();
uintptr_t nofilter_body();
uintptr_t clean_exit();
bool flow_enabled();

uintptr_t translate_insn(uintptr_t guest_pc);
void mark_translate_fault(uintptr_t pc, uint32_t why);

}  // namespace aarch64
}  // namespace jitvm

#endif
