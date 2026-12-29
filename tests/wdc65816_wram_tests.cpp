#include "starfox/assets/rom.hpp"
#include "starfox/simulation/wdc65816.hpp"
#include <array>
#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <source_location>

namespace {
void require(bool value, std::source_location where=std::source_location::current()) {
    if (!value) throw std::runtime_error(std::string(where.file_name())+" line "+std::to_string(where.line())+" WRAM execution regression");
}
}
int main() {
    try {
        starfox::assets::RomImage rom{std::vector<std::uint8_t>(0x8000)};
        for(auto policy:{starfox::simulation::ExecutionPolicy::NativeOnly,
                        starfox::simulation::ExecutionPolicy::AllowInterpreter}) {
            starfox::simulation::Wdc65816 active{rom,nullptr,policy};
            const auto saved=active.save_state();
            active.write8(0x7e0400,0xa5);
            active.set_superfx_execution(true);
            bool load_rejected=false,save_rejected=false;
            try{active.load_state(saved);}catch(const std::runtime_error& error) {
                load_rejected=std::string{error.what()}.find("battery saves remain available")!=std::string::npos;
            }
            try{(void)active.save_state();}catch(const std::runtime_error& error) {
                save_rejected=std::string{error.what()}.find("battery saves remain available")!=std::string::npos;
            }
            require(load_rejected && save_rejected && active.read8(0x7e0400)==0xa5
                && active.execution_policy()==policy);
            active.set_superfx_execution(false);
            active.load_state(saved);
            require(active.read8(0x7e0400)==0 && active.execution_policy()==policy);
        }
        {
            using namespace starfox::simulation;
            Wdc65816 strict{rom,nullptr,ExecutionPolicy::NativeOnly};
            require(strict.execution_policy()==ExecutionPolicy::NativeOnly);
            constexpr std::array<std::uint8_t,2> unknown{0xea,0x6b};
            strict.write_bytes(0x7e0600,unknown);
            Wdc65816Registers registers;bool rejected=false;
            try{(void)strict.call_long(0x7e0600,registers);}catch(const std::runtime_error&){rejected=true;}
            require(rejected && strict.execution_coverage().generic_instructions==0);
            Wdc65816 permissive{rom};
            require(permissive.execution_policy()==ExecutionPolicy::AllowInterpreter);
            strict.load_state(permissive.save_state());
            require(strict.execution_policy()==ExecutionPolicy::NativeOnly);
            constexpr std::array<std::uint8_t,3> emulation{0x38,0xfb,0xea};
            permissive.write_bytes(0x7e0600,emulation);
            const std::array<std::uint32_t,1> stops{0x7e0602};
            (void)permissive.begin_long_task(0x7e0600,registers,stops);
            rejected=false;
            try{strict.load_state(permissive.save_state());}catch(const std::runtime_error&){rejected=true;}
            require(rejected && strict.execution_policy()==ExecutionPolicy::NativeOnly);
        }
#include "classic_collision_native.inl"
#include "classic_strat_native.inl"
#include "sf2_native_steps.inl"
        {
            using namespace starfox::simulation;
            constexpr unsigned source=0x04f002,heap=0x6a61,length=0x930,entry_offset=0x11;
            // A fully covered RAMMISMA template region: PHP/LDA/STA/LDA,
            // conditional loop, STZ/BRA, then CMP. Runtime operands differ
            // from ROM so fetching through the lookup PC would be observable.
            constexpr std::array<std::uint8_t,27> code{0x08,0xa9,0x34,0x12,0x85,0x10,
                0xad,0x40,0x21,0xf0,6,0x3a,0x8d,0,4,0xd0,0xf5,0x9c,0x10,4,
                0x80,0,0xc9,0,0,0xd0,0};
            std::vector<std::uint8_t> image(0x40000);
            std::copy(code.begin(),code.end(),image.begin()+0x27002+entry_offset);
            const starfox::assets::RomImage heap_rom{std::move(image)};
            const auto symbols=starfox::assets::SymbolMap::parse(
                "HEAP $00006a61\nHEAP_RUNMARIOSTART_L $0004f002\nHEAP_PROGLEN $00000930\n"
                "MMX_RAMPROGADDR $007ec60c\nMMX_RAMPROGPTR $007ec60e\n");
            std::array<std::uint8_t,length> program{};
            std::copy(code.begin(),code.end(),program.begin()+entry_offset);
            program[entry_offset+2]=0x78;program[entry_offset+3]=0x56;
            for(unsigned offset:{0x1000U,0x3000U}) {
                const unsigned runtime=0x7e0000U+heap+offset;
                std::vector<std::array<std::uint64_t,11>> expected;
                std::vector<std::uint64_t> expected_ports;
                for(bool native:{false,true}) {
                    Wdc65816 test{heap_rom,native?&symbols:nullptr,
                        native?ExecutionPolicy::NativeOnly:ExecutionPolicy::AllowInterpreter};
                    test.set_execution_diagnostics(true);
                    test.set_superfx_execution(true);test.set_video_sync_polling(true);
                    test.write16(0x7ec60c,std::uint16_t(offset));
                    test.write16(0x7ec60e,std::uint16_t(heap+offset-(source&65535U)));
                    const unsigned base=native?runtime:0x7f0600U,entry=base+entry_offset;
                    test.write_bytes(base,program);test.write16(0x410,0xa5a5);
                    struct Ports {unsigned reads{};std::vector<std::uint64_t> events;bool zero_second{};}
                        ports{0,{},offset==0x3000};
                    test.connect_apu_bus({&ports,
                        [](void* context,std::uint8_t port) -> std::uint8_t {
                            auto& p=*static_cast<Ports*>(context);p.events.push_back(0x10000U+port);
                            if(port)return 0;
                            return p.reads++==0?2:std::uint8_t(p.zero_second?0:1);
                        },nullptr,
                        [](void* context,std::uint64_t cycle) {
                            static_cast<Ports*>(context)->events.push_back(cycle);
                        }});
                    Wdc65816Registers r;r.status=0x45;
                    const std::array<std::uint32_t,2> first_stops{entry+11,entry+22};
                    auto result=test.begin_long_task(entry,r,first_stops,128);
                    for(unsigned phase=0;phase<3;++phase) {
                        const std::array<std::uint64_t,11> actual{test.source_cpu_cycles(),result.instructions,
                            r.a,r.x,r.y,r.stack,r.status,r.direct,r.data_bank,result.stop_address-entry,result.returned};
                        if(!native)expected.push_back(actual);
                        require(actual==expected[phase] && !result.returned);
                        require(result.instructions==(phase==0?5U:phase==1?(offset==0x1000?10U:7U):1U));
                        if(phase<2) {
                            const std::array<std::uint32_t,1> stop{entry+(phase==0?22U:25U)};
                            result=test.resume_task(r,stop,128);
                        }
                    }
                    require(test.read16(0x10)==0x5678 && test.read16(0x400)==(offset==0x1000?0U:1U)
                        && test.read16(0x410)==0);
                    if(!native)expected_ports=ports.events;
                    require(ports.events==expected_ports);
                    const auto coverage=test.execution_coverage();
                    require(native?coverage.translated_dispatch_instructions==(offset==0x1000?16U:13U) &&
                        !coverage.generic_instructions && !coverage.translated_opcode_mismatches:
                        coverage.generic_instructions>0);
                }
                // Instruction-limit diagnostics must retain actual heap PCs,
                // including the addresses recorded inside a translated block.
                Wdc65816 limited{heap_rom,&symbols,ExecutionPolicy::NativeOnly};
                limited.set_superfx_execution(true);limited.set_video_sync_polling(true);
                limited.write16(0x7ec60c,std::uint16_t(offset));
                limited.write16(0x7ec60e,std::uint16_t(heap+offset-(source&65535U)));
                limited.write_bytes(runtime,program);
                Wdc65816Registers r;r.status=4;bool rejected=false;
                try{(void)limited.begin_long_task(runtime+entry_offset,r,{},4);}
                catch(const Wdc65816ExecutionError& error) {
                    std::ostringstream recent;recent<<"recent $"<<std::hex<<runtime+entry_offset;
                    rejected=error.program_address()==runtime+entry_offset+9 &&
                        std::string{error.what()}.find(recent.str())!=std::string::npos;
                }
                require(rejected);
                Wdc65816 changed{heap_rom,&symbols,ExecutionPolicy::NativeOnly};
                changed.set_execution_diagnostics(true);
                changed.set_superfx_execution(true);changed.set_video_sync_polling(true);
                changed.write16(0x7ec60c,std::uint16_t(offset));
                changed.write16(0x7ec60e,std::uint16_t(heap+offset-(source&65535U)));
                changed.write_bytes(runtime,program);changed.write8(runtime+entry_offset+1,0xea);
                rejected=false;
                try{(void)changed.begin_long_task(runtime+entry_offset,r,{},16);}
                catch(const std::runtime_error&){rejected=true;}
                const auto coverage=changed.execution_coverage();
                require(rejected && coverage.first_mismatch_pc==runtime+entry_offset+1 &&
                    coverage.translated_opcode_mismatches==1 && coverage.translated_dispatch_instructions==1 &&
                    coverage.generic_instructions==0);
            }
            // A source copy which would wrap bank $7e is not a live binding.
            Wdc65816 wrapping{heap_rom,&symbols,ExecutionPolicy::NativeOnly};
            wrapping.set_execution_diagnostics(true);
            wrapping.set_superfx_execution(true);wrapping.set_video_sync_polling(true);
            constexpr unsigned invalid_offset=0x9000,invalid_entry=0x7e0000+heap+invalid_offset+entry_offset;
            wrapping.write16(0x7ec60c,invalid_offset);
            wrapping.write16(0x7ec60e,std::uint16_t(heap+invalid_offset-(source&65535U)));
            wrapping.write_bytes(invalid_entry,code);
            Wdc65816Registers r;r.status=4;bool rejected=false;
            try{(void)wrapping.begin_long_task(invalid_entry,r,{},16);}
            catch(const std::runtime_error&){rejected=true;}
            require(rejected && wrapping.execution_coverage().translated_dispatch_instructions==0
                && wrapping.execution_coverage().translated_opcode_mismatches==0);
        }
        starfox::simulation::Wdc65816 cpu{rom};
        {
            starfox::simulation::Wdc65816 diagnosed{rom};
            require(diagnosed.execution_coverage().bootstrap_instructions==2);
            diagnosed.reset_execution_coverage();diagnosed.set_execution_diagnostics(true);
            constexpr std::array<std::uint8_t,2> code{0xea,0x6b};
            diagnosed.write_bytes(0x7e0600,code);
            starfox::simulation::Wdc65816Registers r;
            require(diagnosed.call_long(0x7e0600,r)==2);
            const auto coverage=diagnosed.execution_coverage();
            require(coverage.generic_instructions==2 && coverage.first_generic_pc==0x7e0600
                && coverage.native_instructions==0 && coverage.translated_dispatch_instructions==0);
            diagnosed.set_execution_diagnostics(false);(void)diagnosed.call_long(0x7e0600,r);
            require(diagnosed.execution_coverage().generic_instructions==2);
            diagnosed.reset_execution_coverage();require(diagnosed.execution_coverage().generic_instructions==0);
            diagnosed.set_execution_diagnostics(true);
            diagnosed.set_video_sync_polling(true);diagnosed.set_source_slice_cycles(228);
            constexpr std::array<std::uint8_t,15> native{
                0xe2,0x20,0xc2,0x20,0xb5,0x2b,0x18,0x69,3,0,0x95,0x2b,0xe2,0x20,0x6b};
            diagnosed.write_bytes(0x7fcabe,native);r.x=0x443;r.status=4;
            const auto result=diagnosed.begin_long_task(0x7fcabe,r,{});
            const auto counted=diagnosed.execution_coverage();
            require(result.returned && counted.native_instructions==7
                && counted.native_instructions+counted.translated_dispatch_instructions
                    +counted.generic_instructions==result.instructions);
        }
        for (const auto bank : {0x7e0000U,0x7f0000U}) {
            starfox::simulation::Wdc65816Registers registers;
            constexpr std::array<std::uint8_t,4> routine{0xa9,0x34,0x12,0x6b};
            cpu.write_bytes(bank+0x8000,routine);
            cpu.call_long(bank+0x8000,registers);
            require(registers.a == 0x1234);
            cpu.write8(bank+0x8003,0x60);
            cpu.call_near(bank+0x8000,registers);
            require(registers.a == 0x1234);
            constexpr std::array<std::uint8_t,3> task{0x1a,0xea,0x6b};
            cpu.write_bytes(bank+0x8000,task);
            const std::array stops{bank+0x8001};
            auto result = cpu.begin_long_task(bank+0x8000,registers,stops);
            require(!result.returned && result.stop_address == stops[0] && registers.a == 0x1235);
            result = cpu.resume_task(registers,stops);
            require(result.returned);
        }
        for(unsigned pc:{0x02d7afU,0x02d7e7U,0x22985fU,0x229897U}) {
            const bool reverse=pc==0x02d7e7 || pc==0x229897;
            const bool ex=pc>=0x220000;
            const unsigned scroll=ex?0x1c30:0x19ca,dest=ex?0x1bf0:0x194a;
            std::vector<std::uint8_t> code(0x118000);
            const std::array<unsigned,19> loop{0xb5,0,0x18,0x6d,scroll&255,scroll>>8,
                0x99,dest&255,dest>>8,reverse?0xcaU:0xc8U,reverse?0xcaU:0xc8U,
                reverse?0xc8U:0xe8U,reverse?0xc8U:0xe8U,0xc0,64,0,0xd0,0xee,0x6b};
            for(unsigned delta:{0U,256U})
                std::copy(loop.begin(),loop.end(),code.begin()+(pc>>16)*32768+(pc&32767)+delta);
            for(unsigned n=0;n<64;++n)code[0x123+n]=std::uint8_t(n*9);
            starfox::assets::RomImage image{std::move(code)};
            std::array<std::uint64_t,6> expected{};
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{image};
                starfox::simulation::Wdc65816Registers r;
                r.x=reverse?0x8161:0x8123;r.status=0x45;
                test.write16(scroll,0x7fff);
                const auto steps=test.call_long(pc+delta,r);
                const std::array<std::uint64_t,6> actual{test.source_cpu_cycles(),steps,r.x,r.y,r.a,r.status};
                if(delta)expected=actual;
                require(expected==actual);
                for(unsigned n=0;n<64;n+=2)
                    require(test.read16(dest+n)==std::uint16_t(test.read16(0x8123+(reverse?62-n:n))+0x7fff));
            }
        }
        for(unsigned pc:{0x02ed9dU,0x02edafU,0x02f774U,0x02f78eU}) {
            const bool pair=pc==0x02f774;
            std::vector<std::uint8_t> code(0x18000);
            const std::vector<std::uint8_t> loop=pair?
                std::vector<std::uint8_t>{0x8d,0x18,0x21,0x8d,0x19,0x21,0x88,0xd0,0xf7,0x6b}:
                std::vector<std::uint8_t>{0x8d,0x18,0x21,0xca,0xd0,0xfa,0x6b};
            for(unsigned delta:{0U,256U})
                std::copy(loop.begin(),loop.end(),code.begin()+0x10000+(pc&32767)+delta);
            starfox::assets::RomImage image{std::move(code)};
            std::array<std::uint64_t,5> expected{};
            std::vector<std::uint8_t> memory(65536,0x88);
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{image};
                starfox::simulation::Wdc65816Registers r;
                r.status=pair?0x17:5;r.x=pair?127:32512;r.a=0x5a18;
                test.write8(0x2115,128);
                test.write_vram(0,std::vector<std::uint8_t>(65536,0x88));
                const auto steps=test.call_long(pc+delta,r);
                test.write8(0x2118,71); // check the resulting address as well
                const std::array<std::uint64_t,5> actual{test.source_cpu_cycles(),steps,r.x,r.y,r.status};
                const auto& vram=test.ppu_state().vram;
                if(delta){expected=actual;memory.assign(vram.begin(),vram.end());}
                require(expected==actual && std::equal(memory.begin(),memory.end(),vram.begin()));
            }
        }
        for(unsigned pc:{0x1fd3b2U,0x1fd3bdU,0x0ff611U,0x0ff61cU}) {
            const bool ex=pc<0x100000,extra=pc==0x1fd3bd || pc==0xff61c;
            const unsigned field=extra?(ex?0x1cc7:0x1cc8):4;
            const unsigned count=(ex?57:56)-(extra?0:4);
            std::vector<std::uint8_t> code(0x100000);
            const std::vector<std::uint8_t> loop=extra?
                std::vector<std::uint8_t>{0x9f,std::uint8_t(field),0x1c,0x7e,0xe8,0x88,0xd0,0xf8,0x6b}:
                std::vector<std::uint8_t>{0x95,4,0xe8,0x88,0xd0,0xfa,0x6b};
            for(unsigned delta:{0U,256U})
                std::copy(loop.begin(),loop.end(),code.begin()+(pc>>16)*32768+(pc&32767)+delta);
            starfox::assets::RomImage image{std::move(code)};
            std::array<std::uint64_t,5> expected{};
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{image};
                starfox::simulation::Wdc65816Registers r;
                r.status=0x25;r.x=0x418;r.y=count;
                const auto base=0x7e0000+field+r.x;
                for(unsigned i=base-1;i<=base+count;++i)test.write8(i,0x71);
                const auto steps=test.call_long(pc+delta,r);
                const std::array<std::uint64_t,5> actual{test.source_cpu_cycles(),steps,r.x,r.y,r.status};
                if(delta)expected=actual;
                require(expected==actual && test.read8(base-1)==0x71 && test.read8(base+count)==0x71);
                for(unsigned i=0;i<count;++i)require(test.read8(base+i)==0);
            }
        }
        // Verify each game's sound uploader with delayed acknowledgements,
        // including the exact APU synchronization timestamps and port order.
        for(unsigned pc:{0x248d45U,0x0df6ccU,0x03e3f5U,0x248c72U,0x0df5f9U}) {
            const bool sf2=pc==0x03e3f5;
            const bool banked=pc==0x248c72 || pc==0x0df5f9;
            const auto ptr=std::uint8_t(sf2?0xf2:(pc>>16)==0x24?0xf0:0xfb);
            std::vector<std::uint8_t> code(0x130000);
            const auto offset=(pc>>16)*32768+(pc&32767);
            std::vector<std::uint8_t> routine{0xeb,0xb7,ptr,0xc8,0xeb,0xcd,0x40,0x21,0xd0,
                0xfb,0x1a,0xc2,0x20,0x8d,0x40,0x21,0xe2,0x20,0xca,0xd0,0xeb,0x6b};
            if(banked) {
                routine[20]=0xe0;
                routine.insert(routine.begin()+4,{0xd0,9,0xe6,std::uint8_t(ptr+2),0x64,
                    std::uint8_t(ptr+1),0x64,ptr,0xa0,0,0x80});
            }
            if(sf2) {
                routine[1]=0x20;routine[2]=0x5b;routine[3]=0xe4;
                constexpr std::array<std::uint8_t,11> helper{0xb7,0xf2,0xc8,0xd0,5,0xe6,0xf4,0xa0,0,0x80,0x60};
                std::copy(helper.begin(),helper.end(),code.begin()+0x1e45b);
            }
            for(unsigned delta:{0U,256U})
                std::copy(routine.begin(),routine.end(),code.begin()+offset+delta);
            for(unsigned n=0;n<300;++n)code[n]=std::uint8_t(n*17+5);
            starfox::assets::RomImage image{std::move(code)};
            for(bool delay:{true,false}) {
                struct Ports {
                    std::vector<std::uint64_t> events;
                    std::uint8_t echo{};bool delay{};
                };
                std::vector<std::uint64_t> expected;
                for(unsigned delta:{256U,0U}) {
                    Ports ports{{},0,delay};
                    starfox::simulation::Wdc65816 test{image};
                    test.connect_apu_bus({&ports,
                        [](void* c,std::uint8_t)->std::uint8_t {
                            auto& p=*static_cast<Ports*>(c);
                            if(p.delay && p.echo==17){p.delay=false;return 16;}
                            return p.echo;
                        },
                        [](void* c,std::uint8_t port,std::uint8_t data) {
                            auto& p=*static_cast<Ports*>(c);
                            if(!port)p.echo=data;
                            p.events.push_back(0x10000U+(port<<8)+data);
                        },
                        [](void* c,std::uint64_t cycle){static_cast<Ports*>(c)->events.push_back(cycle);}});
                    starfox::simulation::Wdc65816Registers r;
                    const bool wrap=delay && (sf2 || banked);
                    r.x=300;r.y=wrap?0xfff0:0x8000;r.status=0x64;
                    const auto steps=test.call_long(pc+delta,r);
                    ports.events.insert(ports.events.end(),{test.source_cpu_cycles(),steps,r.a,r.x,r.y,r.status,r.stack});
                    if(delta)expected=ports.events;
                    require(expected==ports.events && r.x==0 && r.y==(wrap?0x811c:0x812c));
                }
            }
        }
        for(bool fetch:{true,false})for(unsigned value:{0U,16U,135U,255U}) {
            std::array<std::uint64_t,9> reference{};
            for(unsigned delta:{0x800U,0U}) {
                starfox::simulation::Wdc65816 test{rom};
                const auto pc=(fetch?0x7f7e75U:0x7f7e9cU)+delta;
                constexpr std::array<std::uint8_t,19> read_path{0xc2,0x20,0xb5,0x2b,0x85,0xef,
                    0xe2,0x20,0xa9,0x44,0x85,0xf1,0xa5,0x58,0x29,0xef,0x85,0x58,0x6b};
                constexpr std::array<std::uint8_t,17> select_entry{0x9b,0xad,0xef,0x18,0xc2,0x20,
                    0x29,0xff,0,0x0a,0x0a,0xaa,0xbf,0xe8,0x7e,0x7f,0x6b};
                if(fetch)test.write_bytes(pc,read_path);else test.write_bytes(pc,select_entry);
                test.write8(0x58,value);test.write8(0x18ef,value);
                test.write8(0x46e,0x41);test.write8(0x46f,0x95);
                test.write8(0x7f7ee9+4*value,value);
                test.set_video_sync_polling(true);
                test.set_source_slice_cycles(228);
                starfox::simulation::Wdc65816Registers r;
                r.a=0xff07;r.x=0x443;r.y=0x500;r.data_bank=0x7e;r.status=0x67;
                const auto result=test.begin_long_task(pc,r,{});
                const std::array<std::uint64_t,9> actual{test.source_cpu_cycles(),result.instructions,
                    r.x,r.y,r.status,r.a,test.read16(0xef),test.read8(0xf1),test.read8(0x58)};
                if(delta)reference=actual;
                require(result.returned && reference==actual);
            }
        }
        // Check every slice boundary against an unmodified copy in WRAM.
        for(unsigned limit:{43U,228U,4000U}) {
            std::vector<std::array<std::uint64_t,7>> expected;
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{rom};
                constexpr std::array<std::uint8_t,9> loop{0x99,0,0,0xc8,0xc8,0xca,0xd0,0xf8,0x6b};
                const auto pc=0x7f744b+delta;
                test.write_bytes(pc,loop);
                test.set_video_sync_polling(true);
                test.set_source_slice_cycles(limit);
                starfox::simulation::Wdc65816Registers r;
                r.a=0xef41;r.x=192;r.y=0x2110;r.data_bank=0x7e;
                auto result=test.begin_long_task(pc,r,{});
                unsigned tick=0;
                for(;;) {
                    const std::array<std::uint64_t,7> actual{test.source_cpu_cycles(),result.instructions,
                        r.x,r.y,r.status,result.returned?0U:result.stop_address-pc,r.a};
                    if(delta)expected.push_back(actual);
                    require(tick<expected.size() && expected[tick++]==actual);
                    if(result.returned)break;
                    result=test.resume_task(r,{});
                }
                require(tick==expected.size());
                for(unsigned row=0;row<192;++row)require(test.read16(0x7e2110+2*row)==0xef41);
            }
        }
        for(const unsigned pc:{0x1fdea1U,0x108016U}) {
            const unsigned dest=pc==0x1fdea1?0x321f:0x3500;
            std::vector<std::uint8_t> code(0x100000);
            const std::array<std::uint8_t,12> loop{0xbf,0,0x80,2,0x9f,std::uint8_t(dest),
                std::uint8_t(dest>>8),0x7e,0xca,0x10,0xf5,0x6b};
            for(unsigned delta:{0U,256U})
                std::copy(loop.begin(),loop.end(),code.begin()+(pc>>16)*32768+(pc&32767)+delta);
            for(unsigned i=0;i<26000;++i)code[65536+i]=std::uint8_t(i*19+5);
            starfox::assets::RomImage image{std::move(code)};
            std::array<std::uint64_t,5> reference{};
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{image};
                starfox::simulation::Wdc65816Registers r;
                r.status=pc==0x1fdea1?0x67:0x47;r.x=pc==0x1fdea1?22977:25949;
                const auto size=r.x+(pc==0x1fdea1?1:2);
                const auto steps=test.call_long(pc+delta,r);
                const std::array<std::uint64_t,5> actual{test.source_cpu_cycles(),steps,r.x,r.a,r.status};
                if(delta)reference=actual;
                require(reference==actual);
                for(int i=0;i<size;++i)require(test.read8(0x7e0000+dest+i)==std::uint8_t(i*19+5));
            }
        }
        // Timer-sensitive calls retain single stepping. Use that path as a
        // reference for the same NMI-style upload in either direction.
        for(const unsigned op:{0x54U,0x44U}) for(const unsigned db:{0U,0x7eU,0x7fU,0x80U}) {
            std::vector<std::uint8_t> code(0x8000);
            code[0]=op;code[1]=db;code[2]=0x80;code[3]=0x6b;
            for(unsigned i=0;i<513;++i)code[256+i]=std::uint8_t(i*13+2);
            starfox::assets::RomImage image{std::move(code)};
            std::array<std::uint64_t,6> reference{};
            for(bool slow:{true,false}) {
                starfox::simulation::Wdc65816 test{image};
                starfox::simulation::Wdc65816Registers r;
                r.status=4;r.stack=0x1fff;r.a=512;r.x=op==0x54?0x8100:0x8300;r.y=op==0x54?0x101:0x301;
                auto steps=test.call_long(0x8000,r,1000,slow);
                const std::array<std::uint64_t,6> actual{test.source_cpu_cycles(),steps,r.x,r.y,r.a,r.status};
                if(slow)reference=actual;
                require(reference==actual && steps==515 && r.data_bank==db);
                for(unsigned i=0;i<513;++i)require(test.read8((db<<16)+0x101+i)==std::uint8_t(i*13+2));
            }
        }
        // Compare native RESET_SPRITES with an identical routine outside
        // its recognized entry point using both games' memory layouts.
        for(const unsigned pc:{0x03d28eU,0x0dc620U}) {
            const unsigned pos=pc==0x03d28eU?0x1636:0x18c0;
            const unsigned buf=pc==0x03d28eU?0x12ec:0x154f;
            std::vector<std::uint8_t> code(0x80000);
            const std::array<std::uint8_t,24> reset{0xc2,0x20,0xa9,0x48,1,0x38,0xed,
                std::uint8_t(pos),std::uint8_t(pos>>8),0x30,0x0d,0xae,std::uint8_t(pos),
                std::uint8_t(pos>>8),0x9e,std::uint8_t(buf),std::uint8_t(buf>>8),
                0xe8,0xe8,0x3a,0x3a,0x10,0xf7,0x60};
            const auto off=(pc>>16)*0x8000+(pc&0x7fff);
            for(unsigned delta:{0U,256U})
                std::copy(reset.begin(),reset.end(),code.begin()+off+delta);
            starfox::assets::RomImage image{std::move(code)};
            starfox::simulation::Wdc65816 test{image};
            for(unsigned used:{0U,1U,124U,326U,328U}) {
                std::array<std::uint64_t,6> expected{};
                for(unsigned delta:{256U,0U}) {
                    starfox::simulation::Wdc65816Registers r;
                    r.status=0x64;
                    test.write16(pos,used);
                    for(unsigned i=0;i<332;++i)test.write8(buf+i,0xa5);
                    const auto start=test.source_cpu_cycles();
                    const auto steps=test.call_near(pc+delta,r);
                    const std::array<std::uint64_t,6> actual{test.source_cpu_cycles()-start,
                        steps,r.a,r.x,r.status,r.stack};
                    if(delta)expected=actual;
                    require(actual==expected);
                    for(unsigned i=0;i<332;++i)
                        require(test.read8(buf+i)==(i>=used && i<330-(used&1)?0:0xa5));
                }
            }
        }
        // Compare both sprite clear loops to an unaccelerated copy in
        // the same ROM bank, including the extra byte after OAM and flags.
        for(const auto entry:{0x03df40U,0x0cbd17U}) {
            const unsigned base=entry==0x03df40U?0x12ecU:0x154fU;
            std::vector<std::uint8_t> code(0x80000);
            const std::array<std::uint8_t,10> loop{0xa2,0x20,0x02,0x9e,
                std::uint8_t(base),std::uint8_t(base>>8),0xca,0x10,0xfa,0x6b};
            const auto offset=(entry>>16)*0x8000+(entry&0x7fff)-3;
            for(unsigned delta:{0U,0x100U})
                std::copy(loop.begin(),loop.end(),code.begin()+offset+delta);
            starfox::assets::RomImage image{std::move(code)};
            starfox::simulation::Wdc65816 test{image};
            std::uint64_t expected{};
            for(unsigned delta:{0x100U,0U}) {
                starfox::simulation::Wdc65816Registers r;
                r.status=0x24;
                for(unsigned i=base-1;i<=base+545;++i)test.write8(i,0xa5);
                const auto start=test.source_cpu_cycles();
                const auto steps=test.call_long(entry-3+delta,r);
                const auto elapsed=test.source_cpu_cycles()-start;
                if(delta)expected=elapsed;
                require(elapsed==expected && steps==545*3+2 && r.x==0xffff && (r.status&0x80));
                require(test.read8(base-1)==0xa5 && test.read8(base+545)==0xa5);
                for(unsigned i=base;i<=base+544;++i)require(test.read8(i)==0);
            }
        }
        for (const auto entry : {0x018000U,0xfe8000U}) {
            starfox::simulation::Wdc65816Registers registers;
            bool rejected = false;
            try { cpu.call_long(entry,registers); }
            catch (const starfox::simulation::Wdc65816ExecutionError&) { rejected = true; }
            require(rejected);
            rejected = false;
            try { (void)cpu.begin_long_task(entry,registers,{}); }
            catch (const starfox::simulation::Wdc65816ExecutionError&) { rejected = true; }
            require(rejected);
        }
        std::cout << "WRAM routines/tasks and unmapped-ROM guards passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
