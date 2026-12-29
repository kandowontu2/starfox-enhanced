#pragma once

#include "cpu/65816/cpu_65c816.h"
#include "starfox/simulation/execution_policy.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <stdexcept>

namespace starfox::simulation::detail {
namespace translated_semantics {

// Reuse the pinned core's instruction and addressing-mode implementations.
// A separate namespace keeps its internal helper names local to this adapter.
#include "cpu/65816/cpu_65c816_instructions.inl"

template<unsigned Width>
struct NativeHandlers {
    using A=std::conditional_t<(Width&0x20U)!=0,std::uint8_t,std::uint16_t>;
    using XY=std::conditional_t<(Width&0x10U)!=0,std::uint8_t,std::uint16_t>;
    using Handler=void (*)(WDC65C816*);
    // A small constexpr table gives compile-time opcode selection without
    // constructing a 256-element recursive type list. No runtime decode is
    // needed on the matching path.
    inline static constexpr Handler handlers[256]{
#define OP_A A
#define OP_XY XY
#define OP(...) &__VA_ARGS__::Exec,
#include "cpu/65816/cpu_65c816_ops_native.inl"
#undef OP
#undef OP_XY
#undef OP_A
    };
};
} // namespace translated_semantics

// Width is the native status register's M/X mask (P & $30). False means no
// state or bus access occurred and the caller must use its normal step path.
// True means exactly one fetched instruction was executed. Mutable-opcode
// mismatches throw after the single fetch under NativeOnly; AllowInterpreter
// retains the original already-fetched dispatch. Event/slice/stop checks remain the caller's
// responsibility at every instruction boundary.
template<std::uint8_t Opcode,unsigned Width,unsigned... Alternatives>
inline bool translated_step(WDC65C816& cpu,std::uint64_t* mismatches=nullptr,
    std::uint32_t* first_mismatch=nullptr,ExecutionPolicy policy=ExecutionPolicy::AllowInterpreter) {
    static_assert((Width&~0x30U)==0,"invalid 65C816 M/X width mask");
    auto& state=cpu.cpu_state;
    const unsigned width=(cpu.mode_long_a?0:0x20)|(cpu.mode_long_xy?0:0x10);
    const unsigned mode=(cpu.mode_long_a?1U:0U)+(cpu.mode_long_xy?2U:0U);
    if(cpu.mode_native_6502 || cpu.mode_emulation || state.mode!=mode ||
        (width!=Width && (... && (width!=(Alternatives>>8)))) ||
        !cpu.breakpoints.empty() ||
        state.pending_interrupts.load(std::memory_order_acquire)+state.interrupts>=3U)return false;
    state.ip&=state.ip_mask;
    const auto address=state.GetCanonicalAddress();
    if(!cpu.tracing.addrs.empty()) {
        cpu.tracing.addrs[cpu.tracing.write++]=address;
        if(cpu.tracing.write==cpu.tracing.addrs.size())cpu.tracing.write=0;
    }
    std::uint8_t fetched;
    cpu.ReadU8(address,fetched);
    // Shared addresses can have different widths, or entirely different
    // instructions, in SF1, EX and SF2. All profiled variants are direct
    // calls. The generic path receives an already-fetched byte exactly once.
    const auto execute=[&]<unsigned Key>() {
        if(fetched!=(Key&255U) || width!=(Key>>8))return false;
        translated_semantics::NativeHandlers<(Key>>8)>::handlers[Key&255U](&cpu);
        return true;
    };
    if(!execute.template operator()<(Width<<8)|Opcode>() &&
       !(... || execute.template operator()<Alternatives>())) {
        if(mismatches) {
            ++*mismatches;
            if(first_mismatch && *first_mismatch==UINT32_MAX)*first_mismatch=address;
        }
        if(policy==ExecutionPolicy::NativeOnly) {
            char message[128];
            std::snprintf(message,sizeof(message),"native-only 65C816 opcode mismatch pc=$%06x width=$%02x opcode=$%02x",
                unsigned(address),width,unsigned(fetched));
            throw std::runtime_error{message};
        }
        cpu.current_instruction_set[fetched](&cpu);
    }
    ++cpu.num_emulated_instructions;
    return true;
}
// Constructor-only CLC/XCE program. These two instruction types are mode
// independent, so they can enter native mode without a runtime decoder.
inline void bootstrap_native_65816(WDC65C816& cpu) {
    const auto step=[&]<std::uint8_t Opcode>() {
        auto& state=cpu.cpu_state;state.ip&=state.ip_mask;
        const auto address=state.GetCanonicalAddress();
        if(!cpu.tracing.addrs.empty()) {
            cpu.tracing.addrs[cpu.tracing.write++]=address;
            if(cpu.tracing.write==cpu.tracing.addrs.size())cpu.tracing.write=0;
        }
        std::uint8_t fetched;cpu.ReadU8(address,fetched);
        (void)fetched; // The constructor has just installed these exact bytes.
        translated_semantics::NativeHandlers<0x30>::handlers[Opcode](&cpu);
        ++cpu.num_emulated_instructions;
    };
    step.template operator()<0x18>();step.template operator()<0xfb>();
}
} // namespace starfox::simulation::detail
