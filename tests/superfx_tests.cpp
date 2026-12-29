#include "starfox/simulation/superfx.hpp"
#include "starfox/simulation/starfox2_screen.hpp"
#include "starfox/assets/rom.hpp"
#include "../third_party/ares_gsu/gsu.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
void require(bool value,const char* message) { if (!value) throw std::runtime_error(message); }
void launch(starfox::simulation::SuperFx& core,std::uint32_t entry) {
    core.write_io(0x34,static_cast<std::uint8_t>(entry>>16));
    core.write_io(0x1e,static_cast<std::uint8_t>(entry));
    core.write_io(0x1f,static_cast<std::uint8_t>(entry>>8));
    (void)core.run();
    require((core.read_io(0x30)&0x20) == 0,"GSU failed to stop");
}
// A deterministic virtual-bus oracle tests the static opcode mapping against
// ares' runtime decoder, including ALT/B modes and ordered callback effects.
struct NativeOpcodeOracle:ares::GSU {
    using n4=ares::n4;
    std::array<std::uint8_t,65536> memory{};
    std::vector<std::uint64_t> events;
    std::uint64_t clocks{};
    void step(ares::u32 count) override {clocks+=count;events.push_back(0x100000000ULL|count);}
    void stop() override {events.push_back(0x200000000ULL);}
    ares::n8 color(ares::n8 source) override {events.push_back(0x300000000ULL|source);return source;}
    void plot(ares::n8 x,ares::n8 y) override {events.push_back(0x400000000ULL|(ares::u32(y)<<8)|x);}
    ares::n8 rpix(ares::n8 x,ares::n8 y) override {events.push_back(0x500000000ULL|(ares::u32(y)<<8)|x);return x^y;}
    ares::n8 pipe() override {
        const auto value=regs.pipeline;regs.pipeline=read(++regs.r[15]);
        regs.r[15].modified=false;return value;
    }
    void syncROMBuffer() override {events.push_back(0x600000000ULL);step(regs.romcl);regs.romcl=0;}
    ares::n8 readROMBuffer() override {syncROMBuffer();return regs.romdr;}
    void syncRAMBuffer() override {events.push_back(0x700000000ULL);step(regs.ramcl);regs.ramcl=0;}
    ares::n8 readRAMBuffer(ares::n16 address) override {syncRAMBuffer();return read(0x700000+address);}
    void writeRAMBuffer(ares::n16 address,ares::n8 data) override {syncRAMBuffer();write(0x700000+address,data);}
    void flushCache() override {events.push_back(0x800000000ULL);}
    ares::n8 read(ares::n24 address,ares::n8 =0) override {
        events.push_back(0x900000000ULL|address);return memory[ares::u32(address)&65535];
    }
    void write(ares::n24 address,ares::n8 data) override {
        events.push_back(0xa00000000ULL|(std::uint64_t(data)<<24)|address);
        memory[ares::u32(address)&65535]=std::uint8_t(data);
    }
#include "../src/simulation/superfx_native_ops.inl"
    void reset(unsigned flags) {
        power();events.clear();clocks=0;
        for(unsigned i=0;i<memory.size();++i)memory[i]=std::uint8_t(i*17+5);
        for(unsigned i=0;i<16;++i) {regs.r[i]=0x80+i*3;regs.r[i].modified=false;}
        regs.r[12]=3;regs.r[15]=0x400;regs.pipeline=0xa5;
        regs.sfr=0x20|flags;regs.sreg=3;regs.dreg=(flags&2)?15:14;
        regs.romcl=5;regs.ramcl=6;regs.romdr=0x5a;
    }
    auto snapshot() const {
        std::vector<std::uint64_t> state{clocks,regs.pipeline,regs.ramaddr,regs.sfr.data,
            regs.sreg,regs.dreg,regs.pbr,regs.rombr,regs.rambr,regs.cbr,regs.scbr,
            regs.scmr,regs.colr,regs.por,regs.cfgr,regs.romcl,regs.romdr,
            regs.ramcl,regs.ramar,regs.ramdr};
        for(const auto& r:regs.r) {state.push_back(r);state.push_back(r.modified);}
        return state;
    }
};
template<std::size_t... Opcode>
auto native_opcode_table(std::index_sequence<Opcode...>) {
    using Step=void (*)(NativeOpcodeOracle&);
    return std::array<Step,sizeof...(Opcode)>{
        +[](NativeOpcodeOracle& core){core.instruction_native<std::uint8_t(Opcode)>();}...};
}
void native_opcode_cases() {
    const auto native=native_opcode_table(std::make_index_sequence<256>{});
    NativeOpcodeOracle reference,translated;
    for(unsigned opcode=0;opcode<256;++opcode)for(unsigned alt=0;alt<4;++alt)
    for(unsigned b:{0U,0x1000U})for(unsigned flags:{0U,0x1eU}) {
        reference.reset((alt<<8)|b|flags);translated.reset((alt<<8)|b|flags);
        reference.instruction(std::uint8_t(opcode));native[opcode](translated);
        require(reference.snapshot()==translated.snapshot() && reference.memory==translated.memory &&
            reference.events==translated.events,"GSU static opcode semantics differ from decoder");
    }
}
}
int main(int argc,char** argv) {
    using namespace starfox::simulation;
    try {
        native_opcode_cases();
        std::array<std::uint8_t,65536> ram{};
        std::vector<std::uint8_t> rom(32768);
        constexpr std::array<std::uint8_t,9> store{0xf0,0x34,0x12,0xf1,0,4,0x31,0,1};
        std::copy(store.begin(),store.end(),rom.begin());
        {
            SuperFx strict{rom,ram,ExecutionPolicy::NativeOnly};
            require(strict.execution_policy()==ExecutionPolicy::NativeOnly,"GSU policy was not retained");
            strict.set_execution_diagnostics(true);
            unsigned callbacks=0;
            const std::array<std::uint32_t,1> watched{0x8000};
            strict.set_instruction_observer({&callbacks,watched,
                [](void* context,const SuperFxInstructionState&){++*static_cast<unsigned*>(context);}});
            strict.write_io(0x1e,0);strict.write_io(0x1f,0x80);
            try{(void)strict.run(1);}catch(const std::runtime_error&){} // Prime only the bootstrap NOP.
            std::array<std::uint8_t,34> before{},after{};
            for(unsigned i=0;i<32;++i)before[i]=strict.read_io(std::uint16_t(i));
            before[32]=strict.read_io(0x30);before[33]=strict.read_io(0x31);
            const auto memory=ram;bool rejected=false;
            try{(void)strict.run();}catch(const std::runtime_error&){rejected=true;}
            for(unsigned i=0;i<32;++i)after[i]=strict.read_io(std::uint16_t(i));
            after[32]=strict.read_io(0x30);after[33]=strict.read_io(0x31);
            require(rejected && callbacks==0 && before==after && ram==memory &&
                strict.execution_coverage().bootstrap_instructions==1 &&
                strict.execution_coverage().generic_instructions==0,
                "native-only GSU fallback prefetched, called observer or changed state");
        }
        {
            SuperFx diagnosed{rom,ram};
            diagnosed.set_execution_diagnostics(true);launch(diagnosed,0x8000);
            const auto coverage=diagnosed.execution_coverage();
            require(coverage.bootstrap_instructions==1 && coverage.generic_instructions==4
                && coverage.first_generic_pc==0x8000,"GSU generic/bootstrap coverage was hidden");
            diagnosed.set_execution_diagnostics(false);launch(diagnosed,0x8000);
            require(diagnosed.execution_coverage().generic_instructions==4,"disabled GSU diagnostics changed counters");
            diagnosed.reset_execution_coverage();
            require(diagnosed.execution_coverage().generic_instructions==0,"GSU coverage reset failed");
        }
        // MOBJ.MC depth-cued colour branch reached on the Meteor route's
        // interception: FROM/LOB/LMS/GETC and its real long-jump delay slot.
        // Bank zero has no profile cases and supplies the decoder oracle.
        {
            constexpr std::array<std::uint8_t,12> colour{
                0xb3,0x9e,0x3d,0xa3,0x29,0x1e,0x53,0xdf,0xff,0x09,0xa2,0x01};
            std::array<std::uint8_t,65536> expected_memory{};
            std::array<std::uint8_t,34> expected_state{};
            for(bool reference:{true,false}) {
                std::vector<std::uint8_t> program(65536);
                const unsigned bank=reference?0U:1U,base=bank*32768U;
                std::copy(colour.begin(),colour.end(),program.begin()+base+0x219f);
                program[base+0x2209]=0x3d; // First instruction at mdo_colour4.
                program[0x434]=0x0b;
                std::array<std::uint8_t,65536> memory{};
                memory[0x52]=0;memory[0x53]=4; // Live m_depthsptr, not a baked operand.
                SuperFx core{program,memory,reference?ExecutionPolicy::AllowInterpreter:ExecutionPolicy::NativeOnly};
                core.set_execution_diagnostics(true);
                struct Context {SuperFx* core;unsigned calls{};} context{&core};
                const std::array<std::uint32_t,1> watched{(bank<<16)|0xa209U};
                core.set_instruction_observer({&context,watched,
                    [](void* opaque,const SuperFxInstructionState& state) {
                        auto& c=*static_cast<Context*>(opaque);++c.calls;
                        require(state.registers[3]==0x400 && state.registers[14]==0x434,
                            "GSU depth-cued colour used stale register or RAM operands");
                        c.core->write_io(0x30,std::uint8_t(c.core->read_io(0x30)&~0x20U));
                    }});
                core.write_io(6,0x34);core.write_io(7,0x12); // r3 colour word.
                core.write_io(0x34,std::uint8_t(bank));
                core.write_io(0x1e,0x9f);core.write_io(0x1f,0xa1);
                require(core.run(50)==11 && context.calls==1,"GSU depth-cued colour lost its jump delay slot");
                std::array<std::uint8_t,34> state{};
                for(unsigned i=0;i<32;++i)state[i]=core.read_io(std::uint16_t(i));
                state[32]=core.read_io(0x30);state[33]=core.read_io(0x31);
                const auto coverage=core.execution_coverage();
                require(coverage.bootstrap_instructions==1 &&
                    (reference?coverage.generic_instructions==10:
                        coverage.generic_instructions==0 && coverage.translated_instructions==10),
                    "GSU depth-cued colour unexpectedly used generic dispatch");
                if(reference){expected_memory=memory;expected_state=state;}
                else require(memory==expected_memory && state==expected_state,
                    "GSU native depth-cued colour differs from the decoder");
            }
        }
        {
            SuperFx core{rom,ram};
            const std::array<std::uint32_t,4> watched{0x8000,0x8003,0x8006,0x8007};
            std::vector<SuperFxInstructionState> observed;
            core.set_instruction_observer({&observed,watched,
                [](void* context,const SuperFxInstructionState& state) {
                    static_cast<std::vector<SuperFxInstructionState>*>(context)->push_back(state);
                }});
            launch(core,0x8000);
            require(ram[0x400] == 0x34 && ram[0x401] == 0x12,"GSU immediate/store/pipeline failure");
            require(observed.size() == watched.size(),"GSU observer reported operand bytes as instructions");
            for (std::size_t i = 0; i < watched.size(); ++i)
                require(observed[i].address == watched[i],"GSU observer pipeline address is incorrect");
            require(observed[2].registers[0] == 0x1234
                && observed[2].registers[1] == 0x400,"GSU observer register snapshot is incorrect");
            // A matching low offset in another bank must not trigger a
            // callback. STOP must still be delivered without a matching hook.
            const std::array<std::uint32_t,2> other{0x18000,0x8003};
            observed.clear();
            core.set_instruction_observer({&observed,other,
                [](void* context,const SuperFxInstructionState& state) {
                    static_cast<std::vector<SuperFxInstructionState>*>(context)->push_back(state);
                }});
            launch(core,0x8000);
            require(observed.size()==2 && observed[0].address==0x8003 && observed[1].address==0x8007,
                "GSU observer alias or STOP filtering failure");
            require(core.irq_pending(),"STOP did not raise GSU IRQ");
            require(core.read_io(0x31)&0x80,"SFR IRQ read failed");
            require(!core.irq_pending(),"SFR read did not acknowledge GSU IRQ");
        }
        {
            constexpr std::array<std::uint8_t,9> branch{0xa0,0x11,0x05,3,1,0xa0,0x22,0,1};
            std::copy(branch.begin(),branch.end(),rom.begin());
            const std::array<std::uint32_t,4> watched{0x8000,0x8002,0x8004,0x8007};
            std::vector<SuperFxInstructionState> observed;
            SuperFx core{rom,ram};
            core.set_instruction_observer({&observed,watched,
                [](void* context,const SuperFxInstructionState& state) {
                    static_cast<std::vector<SuperFxInstructionState>*>(context)->push_back(state);
                }});
            launch(core,0x8000);
            require(observed.size() == watched.size(),"GSU observer lost a branch delay instruction");
            for (std::size_t i = 0; i < watched.size(); ++i)
                require(observed[i].address == watched[i],"GSU observer misidentified a branch target");
            require(observed.back().registers[0] == 0x11,"GSU observer changed branch behavior");
        }
        constexpr std::array<std::uint8_t,19> plot{0xa1,0,0xa2,0,0xa0,5,0x4e,
            0x4c,0x4c,0x4c,0x4c,0x4c,0x4c,0x4c,0x4c,0x3d,0x4c,0,1};
        std::copy(plot.begin(),plot.end(),rom.begin());
        {
            SuperFx core{rom,ram};
            std::vector<SuperFxPlotState> pixels;
            core.set_instruction_observer({&pixels,{},nullptr,
                [](void* context,const SuperFxPlotState& pixel) {
                    static_cast<std::vector<SuperFxPlotState>*>(context)->push_back(pixel);
                }});
            core.write_io(0x3a,0x19);
            launch(core,0x8000);
            require(ram[0] == 0xff && ram[1] == 0 && ram[16] == 0xff && ram[17] == 0,
                "GSU PLOT/RPIX pixel planes differ");
            require(pixels.size()==8,"GSU pixel observer lost native plots");
            for(unsigned x=0;x<8;++x)
                require(pixels[x].x==x && pixels[x].y==0 && pixels[x].colour==5
                    && pixels[x].bits_per_pixel==4 && pixels[x].screen_base==0
                    && pixels[x].screen_height==128,"GSU pixel provenance differs from native planar output");
        }
        // SF2 MSCREEN.MC border-fill quartet, including its LOOP delay slot.
        // Watching the store forces the ordinary interpreter; an observer
        // watching only STOP permits native dispatch and yields the same end
        // snapshot. Also compare partial runs at instruction-budget edges.
        for(unsigned target:{1U,7U})for(unsigned cached:{0U,1U})for(unsigned fast:{0U,1U})
        for(unsigned words:{1U,2U,31U,257U})for(unsigned limit:{3U,7U,19U,2000U}) {
            std::array<std::uint8_t,65536> expected_ram{};
            std::array<std::uint16_t,16> expected_registers{};
            std::array<std::uint8_t,2> expected_status{};
            std::size_t expected_steps{};
            bool expected_limited{};
            for(bool reference:{true,false}) {
                std::array<std::uint8_t,65536> memory{};
                std::vector<std::uint8_t> program(32768);
                const unsigned offset=cached?1U:0U;
                if(cached)program[0]=0x02; // CACHE at $8000, covers the loop.
                const std::array<std::uint8_t,6> body{std::uint8_t(0x30+target),
                    std::uint8_t(0xd0+target),0x3c,std::uint8_t(0xd0+target),0x00,0x01};
                std::copy(body.begin(),body.end(),program.begin()+offset);
                SuperFx core{program,memory};
                const std::array<std::uint32_t,1> watch{0x8000U+offset};
                std::vector<SuperFxInstructionState> events;
                core.set_instruction_observer({&events,reference?std::span<const std::uint32_t>(watch):std::span<const std::uint32_t>{},
                    [](void* context,const SuperFxInstructionState& state) {
                        static_cast<std::vector<SuperFxInstructionState>*>(context)->push_back(state);
                    }});
                const auto reg=[&](unsigned index,unsigned value) {
                    core.write_io(std::uint16_t(index*2),std::uint8_t(value));
                    core.write_io(std::uint16_t(index*2+1),std::uint8_t(value>>8));
                };
                reg(0,0xa541);reg(target,0xfff1);reg(12,words);reg(13,0x8000U+offset);
                reg(14,0x1234); // pending ROM transfer must retain its timing.
                core.write_io(0x39,std::uint8_t(fast));
                core.write_io(0x1e,0);core.write_io(0x1f,0x80);
                bool limited=false;
                std::size_t steps=0;
                try { steps=core.run(limit); }catch(const std::runtime_error&) { limited=true; }
                std::array<std::uint16_t,16> registers{};
                for(unsigned i=0;i<16;++i)registers[i]=std::uint16_t(core.read_io(std::uint16_t(i*2))|
                    (unsigned(core.read_io(std::uint16_t(i*2+1)))<<8));
                const std::array<std::uint8_t,2> status{core.read_io(0x30),core.read_io(0x31)};
                if(reference) {
                    expected_ram=memory;expected_registers=registers;expected_status=status;
                    expected_steps=steps;expected_limited=limited;
                }
                require(memory==expected_ram && registers==expected_registers && status==expected_status &&
                    steps==expected_steps && limited==expected_limited,"GSU native screen-fill parity failure");
                if(!limited)require(!events.empty() && events.back().opcode==0,"GSU native fill lost STOP observer");
            }
        }
        // MDECRU.MC bit loops. Observing the loop body forces individual
        // instructions, including the sentinel branch and LOOP delay slot.
        for(bool literal:{false,true})for(unsigned bits:{1U,0x81U,0xc35ad517U})
        for(unsigned limit:{13U,28U,62U,99U,500U}) {
            const std::vector<std::uint8_t> body=literal
                ?std::vector<std::uint8_t>{0x22,3,0x23,0x97,0xb2,0xc3,9,7,1,0x26,4,0x25,4,0x3c,1}
                :std::vector<std::uint8_t>{3,0x23,0x97,0xb2,0xc3,9,5,1,0x24,4,0x3c,0x22};
            std::vector<std::uint8_t> program(32768);
            program[0]=2; // CACHE
            program[1]=0x22;
            std::copy(body.begin(),body.end(),program.begin()+2);
            std::array<std::uint8_t,34> expected{};
            std::size_t expected_steps{};
            for(bool reference:{true,false}) {
                SuperFx core{program,ram};
                core.set_execution_diagnostics(true);
                const std::array<std::uint32_t,1> watch{0x8002};
                if(reference)core.set_instruction_observer({nullptr,watch,
                    [](void*,const SuperFxInstructionState&){}});
                const auto reg=[&](unsigned index,unsigned value) {
                    core.write_io(std::uint16_t(index*2),std::uint8_t(value));
                    core.write_io(std::uint16_t(index*2+1),std::uint8_t(value>>8));
                };
                reg(2,bits>>16);reg(3,bits);reg(4,0x8aa5);reg(5,0xc7dd);reg(6,0x5ab3);
                reg(12,18);reg(13,0x8002);reg(15,0x8000);
                std::size_t steps=0;
                try { steps=core.run(limit); }catch(const std::runtime_error&) {}
                std::array<std::uint8_t,34> actual{};
                for(unsigned i=0;i<32;++i)actual[i]=core.read_io(std::uint16_t(i));
                actual[32]=core.read_io(0x30);actual[33]=core.read_io(0x31);
                if(reference) {expected=actual;expected_steps=steps;}
                require(actual==expected && steps==expected_steps && (limit<500 || steps),
                    "SF2 cached decrunch loop diverged from individual instructions");
                if(!reference && bits>0xffff && limit==500)
                    require(core.execution_coverage().translated_instructions>0,"Decrunch fast path not exercised");
            }
        }
        // MDRAWP.MC hlines2: native LOOP/PLOT must retain every plotted pixel,
        // including the final branch-delay pixel, and the RPIX cache flush.
        for(unsigned fast:{0U,1U})for(unsigned words:{1U,9U,257U}) {
            std::vector<std::uint64_t> expected_pixels;
            std::array<std::uint8_t,65536> expected_ram{};
            std::array<std::uint16_t,16> expected_registers{};
            std::array<std::uint8_t,2> expected_status{};
            std::size_t expected_steps=0;
            // Compare watched instruction dispatch, conservative passive
            // callbacks, and explicitly read-only passive batching.
            for(unsigned observer_mode:{0U,1U,2U}) {
                const bool reference=observer_mode==0;
                std::vector<std::uint8_t> program(32768);
                constexpr std::array<std::uint8_t,9> code{0xa0,5,0x4e,0x3c,0x4c,0x3d,0x4c,0,1};
                std::copy(code.begin(),code.end(),program.begin());
                std::array<std::uint8_t,65536> memory{};
                SuperFx core{program,memory};
                const std::array<std::uint32_t,1> watched{0x8003U};
                std::vector<std::uint64_t> pixels;
                core.set_instruction_observer({&pixels,
                    reference?std::span<const std::uint32_t>(watched):std::span<const std::uint32_t>{},
                    [](void*,const SuperFxInstructionState&) {},
                    [](void* context,const SuperFxPlotState& p) {
                        static_cast<std::vector<std::uint64_t>*>(context)->push_back(
                            p.x|(std::uint64_t(p.y)<<8)|(std::uint64_t(p.colour)<<16)|
                            (std::uint64_t(p.bits_per_pixel)<<24)|(std::uint64_t(p.screen_base)<<32)|
                            (std::uint64_t(p.screen_height)<<48));
                    },observer_mode==2});
                const auto reg=[&](unsigned index,unsigned value) {
                    core.write_io(std::uint16_t(index*2),std::uint8_t(value));
                    core.write_io(std::uint16_t(index*2+1),std::uint8_t(value>>8));
                };
                reg(1,251);reg(2,7);reg(12,words);reg(13,0x8003);
                core.write_io(0x39,std::uint8_t(fast));core.write_io(0x3a,0x19);
                core.write_io(0x1e,0);core.write_io(0x1f,0x80);
                const auto steps=core.run();
                std::array<std::uint16_t,16> registers{};
                for(unsigned i=0;i<16;++i)registers[i]=std::uint16_t(core.read_io(std::uint16_t(i*2))|
                    (unsigned(core.read_io(std::uint16_t(i*2+1)))<<8));
                const std::array<std::uint8_t,2> status{core.read_io(0x30),core.read_io(0x31)};
                if(reference) {
                    expected_pixels=pixels;expected_ram=memory;
                    expected_registers=registers;expected_status=status;expected_steps=steps;
                }
                require(pixels.size()==words && pixels==expected_pixels && memory==expected_ram &&
                    registers==expected_registers && status==expected_status && steps==expected_steps,
                    "GSU native plot-line passive observer parity failure");
            }
        }
        // An unannotated callback can change the loop target. Native dispatch
        // must return after that pixel and recheck the target before batching.
        // Watching LOOP supplies the ordinary-dispatch reference execution.
        for(bool replace_observer:{false,true})for(unsigned fast:{0U,1U}) {
            std::array<std::uint8_t,65536> expected_ram{};
            std::array<std::uint8_t,34> expected_state{};
            std::vector<unsigned> expected_pixels;
            std::size_t expected_steps{};
            for(bool reference:{true,false}) {
                std::vector<std::uint8_t> program(32768);
                constexpr std::array<std::uint8_t,9> code{0xa0,5,0x4e,0x3c,0x4c,0x3d,0x4c,0,1};
                std::copy(code.begin(),code.end(),program.begin());
                std::array<std::uint8_t,65536> memory{};
                SuperFx core{program,memory};
                struct Context {SuperFx* core;std::vector<unsigned> pixels;bool replace_observer;}
                    context{&core,{},replace_observer};
                const std::array<std::uint32_t,1> watched{0x8003};
                core.set_instruction_observer({&context,
                    reference?std::span<const std::uint32_t>(watched):std::span<const std::uint32_t>{},
                    [](void*,const SuperFxInstructionState&) {},
                    [](void* opaque,const SuperFxPlotState& pixel) {
                        auto& state=*static_cast<Context*>(opaque);
                        state.pixels.push_back(pixel.x|(unsigned(pixel.y)<<8)|(unsigned(pixel.colour)<<16));
                        if(state.pixels.size()==1) {
                            state.core->write_io(0x1a,0x07); // r13 = STOP, not LOOP.
                            state.core->write_io(0x1b,0x80);
                            if(state.replace_observer)
                                state.core->set_instruction_observer({&state,{},nullptr,
                                    [](void* opaque,const SuperFxPlotState& pixel) {
                                        static_cast<Context*>(opaque)->pixels.push_back(pixel.x|
                                            (unsigned(pixel.y)<<8)|(unsigned(pixel.colour)<<16));
                                    },true});
                        }
                    }}); // Deliberately omit the capability flag.
                core.write_io(0x18,9);core.write_io(0x1a,3);core.write_io(0x1b,0x80);
                core.write_io(0x39,std::uint8_t(fast));core.write_io(0x3a,0x19);
                core.write_io(0x1e,0);core.write_io(0x1f,0x80);
                const auto steps=core.run(100);
                std::array<std::uint8_t,34> state{};
                for(unsigned i=0;i<32;++i)state[i]=core.read_io(std::uint16_t(i));
                state[32]=core.read_io(0x30);state[33]=core.read_io(0x31);
                if(reference) {
                    expected_ram=memory;expected_state=state;
                    expected_pixels=context.pixels;expected_steps=steps;
                }
                require(context.pixels.size()==2 && context.pixels==expected_pixels && memory==expected_ram &&
                    state==expected_state && steps==expected_steps,
                    "GSU mutating plot observer failed to invalidate native loop guards");
            }
        }
        if (argc == 3) {
            const auto image = starfox::assets::RomImage::load(argv[1]);
            const auto symbols = starfox::assets::SymbolMap::load(argv[2]);
            const auto address = [&](const char* name) {
                const auto& values = symbols.find(name);
                require(values.size() == 1,"Missing SF2 parity symbol");
                return values.front();
            };
            const auto put = [&](const char* name,std::uint16_t value) {
                const auto index = address(name)&0xffff;
                ram[index] = static_cast<std::uint8_t>(value);
                ram[(index+1)&0xffff] = static_cast<std::uint8_t>(value>>8);
            };
            for (unsigned mode = 0; mode < 4; ++mode) {
                Starfox2Screen screen{224,96,80,2,1,2,14,0x400,0x800,336,0x1000,
                    mode == 1,mode == 2,mode == 3};
                ram.fill(0);
                put("M_SCREENWIDTH",screen.width); put("M_SCREENHEIGHT",screen.height);
                put("M_SCREENVHEIGHT",screen.visible_height);
                put("M_SCREEN3DXPOS_1",screen.x1); put("M_SCREEN3DYPOS_1",screen.y1);
                put("M_SCREEN3DXPOS_2",screen.x2); put("M_SCREEN3DYPOS_2",screen.y2);
                put("M_SCREEN3DPALETTE_1",screen.palette1); put("M_SCREEN3DPALETTE_2",screen.palette2);
                put("M_BLANKCHAR",screen.blank_character); put("M_BLANKPALETTE",screen.blank_palette);
                put("M_SCREENMODE",mode == 1 ? address("SM_TWOSCREEN")
                    : mode == 2 ? address("SM_3DGLASSES") : mode == 3 ? address("SM_NOBORDER") : 0);
                SuperFx core{image.bytes(),ram};
                launch(core,address("MSETUPSCREEN"));
                const auto expected = starfox2_screen_tilemap(screen);
                const auto base = address("DEC_BASE");
                for (std::size_t i = 0; i < expected.size(); ++i)
                    require((ram[base+i*2] | (ram[base+i*2+1]<<8)) == expected[i],"SF2 source GSU screen parity failure");
            }
            std::cout << "SF2 source GSU screen parity passed for four modes\n";
            // Mission Game Over loads the A15 graphics and palette. Watch
            // both loop heads to compare with uncombined source execution.
            for(auto name:{"A15_CCR","A15_PCR"}) {
                const auto end=address(name);
                const std::array<std::uint32_t,2> watch{address("MDECLOOP")+0x4dU,address("MGETBITS2")};
                std::vector<std::uint8_t> expected;
                std::size_t instructions{};
                for(bool reference:{true,false}) {
                    ram.fill(0);
                    put("M_ENDDATA",std::uint16_t(end));
                    put("M_ENDDATABNK",std::uint16_t(end>>16));
                    put("M_DECADDR",std::uint16_t(address("DEC_BASE")));
                    SuperFx core{image.bytes(),ram};
                    if(reference)core.set_instruction_observer({nullptr,watch,
                        [](void*,const SuperFxInstructionState&){}});
                    const auto entry=address("MDECRUNCH");
                    core.write_io(0x34,std::uint8_t(entry>>16));
                    core.write_io(0x1e,std::uint8_t(entry));
                    core.write_io(0x1f,std::uint8_t(entry>>8));
                    const auto count=core.run();
                    std::vector<std::uint8_t> actual(ram.begin(),ram.end());
                    for(unsigned i=0;i<64;++i)actual.push_back(core.read_io(std::uint16_t(i)));
                    if(reference) {expected=actual;instructions=count;}
                    require(count==instructions && actual==expected && count>100,
                        "SF2 Game Over decompression changed RAM, registers or instruction count");
                }
            }
        }
        std::cout << "GSU pipeline, memory, IRQ and pixel checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
