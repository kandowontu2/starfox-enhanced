#include "starfox/simulation/superfx.hpp"
#include "../../third_party/ares_gsu/gsu.hpp"

#include <algorithm>
#include <stdexcept>
#include <sstream>

namespace ares {
struct SuperFX : GSU {
    std::span<const std::uint8_t> rom;
    std::span<std::uint8_t> ram;
    std::uint64_t clocks{};
    std::uint32_t pipeline_address{UINT32_MAX};
    starfox::simulation::SuperFxInstructionObserver observer;
    bool execution_diagnostics{};
    starfox::simulation::SuperFxExecutionCoverage coverage;
    starfox::simulation::ExecutionPolicy policy;
    // Most GSU instructions never enter a scene hook. Reject them with
    // one small lookup; compare the full banked address on a possible hit.
    std::array<bool,1024> hook_offsets{};
    bool observes(std::uint32_t address) const noexcept {
        return hook_offsets[address&1023] &&
            std::find(observer.addresses.begin(),observer.addresses.end(),address)!=observer.addresses.end();
    }
    SuperFX(std::span<const std::uint8_t> source, std::span<std::uint8_t> memory,
        starfox::simulation::ExecutionPolicy execution_policy)
        : rom(source), ram(memory), policy(execution_policy) {
        if (rom.empty() || ram.empty() || (rom.size() & (rom.size()-1)) || (ram.size() & (ram.size()-1)))
            throw std::invalid_argument("Super FX memory must have power-of-two sizes");
        power();
        for (auto& valid : cache.valid) valid = false;
        for (auto& pixel : pixelcache) { pixel.offset = 0xffff; pixel.bitpend = 0; }
        regs.romcl = regs.ramcl = 0;
        regs.romdr = regs.ramdr = regs.ramar = 0;
    }
    void step(u32 count) override {
        clocks += count;
        if (regs.romcl) {
            regs.romcl -= std::min(count,regs.romcl);
            if (!regs.romcl) {
                regs.sfr.r = 0;
                regs.romdr = read((regs.rombr<<16) + regs.r[14]);
            }
        }
        if (regs.ramcl) {
            regs.ramcl -= std::min(count,regs.ramcl);
            if (!regs.ramcl) write(0x700000 + (regs.rambr<<16) + regs.ramar,regs.ramdr);
        }
    }
    void stop() override;
    n8 color(n8 source) override;
    void plot(n8 x,n8 y) override;
    n8 rpix(n8 x,n8 y) override;
    void flushPixelCache(PixelCache& pixel);
    void observePlot(n8 x, n8 y, n8 colour) {
        if (!observer.plot) return;
        static constexpr std::uint16_t heights[]{128, 160, 192, 256};
        observer.plot(observer.context, {static_cast<std::uint8_t>(x),
            static_cast<std::uint8_t>(y), static_cast<std::uint8_t>(colour),
            static_cast<std::uint8_t>(2U << (regs.scmr.md - (regs.scmr.md >> 1U))),
            static_cast<std::uint16_t>(regs.scbr << 10U),
            heights[regs.por.obj ? 3U : regs.scmr.ht]});
    }
    void syncROMBuffer() override { if (regs.romcl) step(regs.romcl); }
    n8 readROMBuffer() override { syncROMBuffer(); return regs.romdr; }
    void updateROMBuffer() { regs.sfr.r = 1; regs.romcl = regs.clsr ? 5 : 6; }
    void syncRAMBuffer() override { if (regs.ramcl) step(regs.ramcl); }
    n8 readRAMBuffer(n16 address) override {
        syncRAMBuffer(); return read(0x700000 + (regs.rambr<<16) + address);
    }
    void writeRAMBuffer(n16 address,n8 value) override {
        syncRAMBuffer(); regs.ramcl = regs.clsr ? 5 : 6; regs.ramar = address; regs.ramdr = value;
    }
    void flushCache() override { for (auto& valid : cache.valid) valid = false; }
    n8 read(n24 address,n8 fallback = 0) override {
        const u32 location = address;
        if ((location&0xc00000) == 0)
            return rom[(((location&0x3f0000)>>1) | (location&0x7fff)) & (rom.size()-1)];
        if ((location&0xe00000) == 0x400000) return rom[location & (rom.size()-1)];
        if ((location&0xfe0000) == 0x700000) return ram[location & (ram.size()-1)];
        return fallback;
    }
    void write(n24 address,n8 value) override {
        if ((address&0xfe0000) == 0x700000) ram[address & (ram.size()-1)] = static_cast<std::uint8_t>(value);
    }
    n8 readOpcode(n16 address) {
        const n16 offset = address-regs.cbr;
        if (offset < 512) {
            if (!cache.valid[offset>>4]) {
                u32 out = offset&0xfff0;
                u32 source = (regs.pbr<<16) + ((regs.cbr+out)&0xfff0);
                for (unsigned i = 0; i < 16; ++i) { step(regs.clsr ? 5 : 6); cache.buffer[out++] = read(source++); }
                cache.valid[offset>>4] = true;
            } else step(regs.clsr ? 1 : 2);
            return cache.buffer[offset];
        }
        if (regs.pbr <= 0x5f) syncROMBuffer(); else syncRAMBuffer();
        step(regs.clsr ? 5 : 6);
        return read((regs.pbr<<16)|address);
    }
    n8 pipe() override {
        const n8 result = regs.pipeline;
        regs.pipeline = readOpcode(++regs.r[15]);
        pipeline_address = (regs.pbr << 16) | regs.r[15];
        regs.r[15].modified = false;
        return result;
    }
    n8 peekOpcode(n16 address) {
        const n16 offset=address-regs.cbr;
        if(offset<512 && cache.valid[offset>>4])return cache.buffer[offset];
        return read((regs.pbr<<16)|address);
    }
    void nativePrefetch() {
        regs.pipeline=readOpcode(regs.r[15]);
        pipeline_address=(regs.pbr<<16)|regs.r[15];
        regs.r[15].modified=false;
    }
    void nativeFinish() {
        if(regs.r[14].modified) { regs.r[14].modified=false;updateROMBuffer(); }
        if(regs.r[15].modified)regs.r[15].modified=false;else ++regs.r[15];
    }
    // MDECRU.MC: shift a bit out of R2:R3 and into R5:R6 (literal)
    // or R4 (command). Stop before the sentinel branches to a ROM refill.
    // Only combine complete iterations on already resident cache lines.
    std::size_t nativeDecrunchBits(std::size_t budget) {
        const bool literal=regs.pipeline==0x22;
        const unsigned length=literal?15U:12U, instructions=length-1U;
        const unsigned start=pipeline_address&65535U;
        if((!literal && regs.pipeline!=0x03) || budget<instructions ||
           start+length>=65535U || regs.r[13]!=start || regs.r[15]!=start+1 ||
           (pipeline_address>>16)!=regs.pbr || !regs.r[12] || regs.r[14].modified ||
           regs.sfr.alt1 || regs.sfr.alt2 ||
           (!literal && (regs.sreg!=2 || regs.dreg!=2)))return 0;
        const unsigned offset=n16(start-regs.cbr);
        if(offset+length>=512 || !cache.valid[offset>>4] || !cache.valid[(offset+length)>>4])return 0;
        static constexpr unsigned char literals[]{0x22,0x03,0x23,0x97,0xb2,0xc3,0x09,0,0x01,0x26,0x04,0x25,0x04,0x3c,0x01};
        static constexpr unsigned char commands[]{0x03,0x23,0x97,0xb2,0xc3,0x09,0,0x01,0x24,0x04,0x3c,0x22};
        const auto* code=literal?literals:commands;
        for(unsigned i=0;i<length;++i) {
            // BEQ displacement is never used by a non-refilling iteration.
            if(i!=(literal?7U:6U) && cache.buffer[offset+i]!=code[i])return 0;
            if(observer.before_instruction && observes(pipeline_address+i))return 0;
        }
        u32 bits=(u32(regs.r[2])<<16)|regs.r[3];
        u32 out=literal?(u32(regs.r[5])<<16)|regs.r[6]:u32(regs.r[4]);
        const auto limit=std::min<std::size_t>(regs.r[12],budget/instructions);
        unsigned count=0,carry=0;
        while(count<limit && bits>1) {
            carry=(out>>(literal?31:15))&1U;
            out=(out<<1)|(bits&1U);
            bits>>=1;
            ++count;
        }
        if(!count)return 0;
        step(count*length*(regs.clsr?1U:2U));
        regs.r[2]=bits>>16;regs.r[3]=bits&65535U;
        regs.r[0]=(bits>>16)|(bits&65535U);
        if(literal) {regs.r[5]=out>>16;regs.r[6]=out&65535U;}
        else regs.r[4]=out&65535U;
        regs.r[12]-=count;
        regs.sfr.cy=carry;
        regs.sfr.z=regs.r[12]==0;
        regs.sfr.s=(regs.r[12]&0x8000U)!=0;
        regs.reset();
        if(!literal)instructionWITH(2);
        // LOOP prefetches its delay slot, then the slot fetches either
        // the branch target or the instruction immediately after it.
        const unsigned advance=regs.r[12]?0U:length;
        pipeline_address+=advance;
        regs.pipeline=cache.buffer[offset+advance];
        regs.r[15]=start+advance+1;
        return count*instructions;
    }
    std::size_t nativeScreenFill(std::size_t budget) {
        // SF2 MARIO/MDRAWLIS.MC mclrbitmap (r1), and MSCREEN.MC
        // msetblank/mset3dscreen (r7): STW [rN]; INC rN; LOOP; INC rN.
        // Specialize instruction dispatch only. Every opcode/cache fetch,
        // buffered RAM write and clock step still uses the ares operations.
        const u32 address=pipeline_address,start=address&65535U;
        const u32 target=static_cast<u32>(regs.pipeline)&15U;
        if(budget<4 || regs.pipeline<0x30 || regs.pipeline>0x3b || regs.pbr>0x5f ||
            address==UINT32_MAX || (address>>16)!=regs.pbr || start>0xfffb || regs.r[15]!=start+1 ||
            regs.r[13]!=start || !regs.r[12] || regs.sfr.alt1 || regs.sfr.alt2 ||
            peekOpcode(start+1)!=0xd0+target || peekOpcode(start+2)!=0x3c ||
            peekOpcode(start+3)!=0xd0+target)return 0;
        if(observer.before_instruction)
            for(u32 i=0;i<4;++i)if(observes(address+i))return 0;
        std::size_t count=0;
        do {
            nativePrefetch();instructionStore(target);nativeFinish();
            nativePrefetch();instructionINC(target);nativeFinish();
            nativePrefetch();instructionLOOP();nativeFinish();
            nativePrefetch();instructionINC(target);nativeFinish();
            count+=4;
        }while(regs.r[12] && budget-count>=4);
        return count;
    }
    std::size_t nativePlotLine(std::size_t budget) {
        // MARIO/MDRAWP.MC hlines2 and MYDRAW.MC PlotScanLine: LOOP/PLOT.
        // Retain PLOT and the complete two-entry pixel-cache implementation.
        const u32 address=pipeline_address,start=address&65535U;
        if(budget<2 || regs.pipeline!=0x3c || regs.pbr>0x5f ||
            address==UINT32_MAX || (address>>16)!=regs.pbr || start>0xfffd || regs.r[15]!=start+1 ||
            regs.r[13]!=start || !regs.r[12] || peekOpcode(start+1)!=0x4c)return 0;
        if(observer.before_instruction && (observes(address)||observes(address+1)))return 0;
        const bool plot_may_mutate=observer.plot && !observer.plot_is_read_only;
        std::size_t count=0;
        do {
            nativePrefetch();instructionLOOP();nativeFinish();
            nativePrefetch();instructionPLOT_RPIX();nativeFinish();
            count+=2;
            // Reconsider all guards after callbacks which may change the GSU
            // or observer. Passive recorders retain every PLOT and callback
            // while permitting the already guarded loop to continue.
            if(plot_may_mutate)break;
        }while(regs.r[12] && budget-count>=2);
        return count;
    }
    void observeInstruction(n8 opcode,std::uint32_t address) {
        if (observer.before_instruction && (opcode == 0 || observes(address))) {
            starfox::simulation::SuperFxInstructionState state;
            state.address = address;
            state.opcode = opcode;
            for (std::size_t i = 0; i < state.registers.size(); ++i)
                state.registers[i] = static_cast<std::uint16_t>(regs.r[i]);
            observer.before_instruction(observer.context, state);
        }
    }
#include "superfx_native_ops.inl"
    template<std::uint8_t Opcode,bool Bootstrap=false>
    void execute_native() {
        const auto address=pipeline_address;
        nativePrefetch();
        observeInstruction(Opcode,address);
        instruction_native<Opcode>();
        nativeFinish();
        if(execution_diagnostics) {
            if constexpr(Bootstrap)++coverage.bootstrap_instructions;
            else ++coverage.translated_instructions;
        }
    }
    template<std::uint8_t Opcode,std::uint8_t... Alternatives>
    bool native_step() {
        // The pipeline byte, not memory at R15, is the next instruction.
        // Reject every mismatch before any fetch or callback, including STOP.
        if(!regs.sfr.g)return false;
        if(regs.pipeline==Opcode) {
            execute_native<Opcode>();
            return true;
        }
        if constexpr(sizeof...(Alternatives)>0)
            return (native_step<Alternatives>() || ...);
        return false;
    }
    std::size_t nativeProfileBlock(std::size_t budget) {
#if __has_include("superfx_native_blocks.inl")
        std::size_t count=0;
        switch(pipeline_address) {
#include "superfx_native_blocks.inl"
        default:return 0;
        }
#else
        (void)budget;
        return 0;
#endif
    }
    void execute() {
        if(policy==starfox::simulation::ExecutionPolicy::NativeOnly) {
            std::ostringstream message;
            message<<"native-only GSU missing instruction variant pc=$"<<std::hex<<pipeline_address
                <<" opcode=$"<<unsigned(regs.pipeline);
            throw std::runtime_error{message.str()};
        }
        const n8 opcode=regs.pipeline;
        const auto address=pipeline_address;
        nativePrefetch();
        observeInstruction(opcode,address);
        instruction(opcode);
        nativeFinish();
        if(execution_diagnostics) {
            if(address==UINT32_MAX && opcode==0x01)++coverage.bootstrap_instructions;
            else {
                ++coverage.generic_instructions;
                if(coverage.first_generic_pc==UINT32_MAX)coverage.first_generic_pc=address;
            }
        }
    }
};

#include "../../third_party/ares_gsu/core.cpp"
} // namespace ares

namespace starfox::simulation {
struct SuperFx::Impl : ares::SuperFX { using ares::SuperFX::SuperFX; };
SuperFx::SuperFx(std::span<const std::uint8_t> rom,std::span<std::uint8_t> ram)
    : SuperFx(rom,ram,ExecutionPolicy::AllowInterpreter) {}
SuperFx::SuperFx(std::span<const std::uint8_t> rom,std::span<std::uint8_t> ram,ExecutionPolicy policy)
    : impl_(std::make_unique<Impl>(rom,ram,policy)) {}
ExecutionPolicy SuperFx::execution_policy() const noexcept {return impl_->policy;}
SuperFx::~SuperFx() = default;
bool SuperFx::irq_pending() const noexcept { return impl_->regs.sfr.irq; }
void SuperFx::set_execution_diagnostics(bool enabled) noexcept {impl_->execution_diagnostics=enabled;}
void SuperFx::reset_execution_coverage() noexcept {impl_->coverage={};}
SuperFxExecutionCoverage SuperFx::execution_coverage() const noexcept {return impl_->coverage;}
void SuperFx::set_instruction_observer(SuperFxInstructionObserver observer) noexcept {
    impl_->observer = observer;
    impl_->hook_offsets.fill(false);
    for(auto address:observer.addresses)impl_->hook_offsets[address&1023]=true;
}

std::uint8_t SuperFx::read_io(std::uint16_t address) {
    auto& core = *impl_;
    auto& regs = core.regs;
    address &= 0x3ff;
    if (address >= 0x100 && address <= 0x2ff) return core.cache.buffer[(address-0x100+regs.cbr)&511];
    if (address <= 0x1f) return static_cast<std::uint8_t>(regs.r[address>>1] >> ((address&1)*8));
    switch (address) {
    case 0x30: return static_cast<std::uint8_t>(regs.sfr);
    case 0x31: { const auto value = static_cast<std::uint8_t>(regs.sfr>>8); regs.sfr.irq = 0; return value; }
    case 0x34: return static_cast<std::uint8_t>(regs.pbr);
    case 0x36: return static_cast<std::uint8_t>(regs.rombr);
    case 0x3b: return static_cast<std::uint8_t>(regs.vcr);
    case 0x3c: return regs.rambr;
    case 0x3e: return static_cast<std::uint8_t>(regs.cbr);
    case 0x3f: return static_cast<std::uint8_t>(regs.cbr>>8);
    default: return 0;
    }
}
void SuperFx::write_io(std::uint16_t address,std::uint8_t value) {
    auto& core = *impl_;
    auto& regs = core.regs;
    address &= 0x3ff;
    if (address >= 0x100 && address <= 0x2ff) {
        const auto offset = (address-0x100+regs.cbr)&511;
        core.cache.buffer[offset] = value;
        if ((offset&15) == 15) core.cache.valid[offset>>4] = true;
        return;
    }
    if (address <= 0x1f) {
        auto& target = regs.r[address>>1];
        target = (address&1) ? (target&0xff)|(unsigned(value)<<8) : (target&0xff00)|value;
        if ((address>>1) == 14) core.updateROMBuffer();
        if (address == 0x1f) {
            regs.sfr.g = 1;
            core.pipeline_address = UINT32_MAX;
        }
        return;
    }
    switch (address) {
    case 0x30: {
        const bool running = regs.sfr.g;
        regs.sfr = (regs.sfr&0xff00)|value;
        if (running && !regs.sfr.g) { regs.cbr = 0; core.flushCache(); }
        break;
    }
    case 0x31: regs.sfr = (regs.sfr&0xff)|(unsigned(value)<<8); break;
    case 0x33: regs.bramr = value&1; break;
    case 0x34: regs.pbr = value&0x7f; core.flushCache(); break;
    case 0x37: regs.cfgr = value; break;
    case 0x38: regs.scbr = value; break;
    case 0x39: regs.clsr = value&1; break;
    case 0x3a: regs.scmr = value; break;
    }
}
std::size_t SuperFx::run(std::size_t instruction_limit) {
    std::size_t count = 0;
    while (impl_->regs.sfr.g) {
        if (count == instruction_limit) {
            std::ostringstream message;
            message << "Super FX instruction limit at $" << std::hex
                << ((impl_->regs.pbr<<16)|impl_->regs.r[15]);
            throw std::runtime_error(message.str());
        }
        // Launching the chip primes its instruction pipeline with a known
        // NOP. Execute that host bootstrap directly as well as the ROM code.
        if(impl_->pipeline_address==UINT32_MAX && impl_->regs.pipeline==0x01) {
            impl_->execute_native<0x01,true>();
            ++count;
            continue;
        }
        if((impl_->regs.pipeline==0x22 || impl_->regs.pipeline==0x03) &&
            impl_->regs.r[13]==(impl_->pipeline_address&65535U)) {
            if(const auto steps=impl_->nativeDecrunchBits(instruction_limit-count)) {
                if(impl_->execution_diagnostics)impl_->coverage.translated_instructions+=steps;
                count+=steps;
                continue;
            }
        }
        if(const auto steps=impl_->nativeScreenFill(instruction_limit-count)) {
            if(impl_->execution_diagnostics)impl_->coverage.native_fill_instructions+=steps;
            count+=steps;
            continue;
        }
        if(const auto steps=impl_->nativePlotLine(instruction_limit-count)) {
            if(impl_->execution_diagnostics)impl_->coverage.native_plot_instructions+=steps;
            count+=steps;
            continue;
        }
        if(const auto steps=impl_->nativeProfileBlock(instruction_limit-count)) {
            count+=steps;
            continue;
        }
        ++count;
        impl_->execute();
    }
    impl_->syncRAMBuffer();
    return count;
}
} // namespace starfox::simulation
