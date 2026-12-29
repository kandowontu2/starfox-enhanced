    // COLDET.ASM CHKCOLLNXT is shared by SF1 and EX. The profiles record
    // 8,564 and 9,019 entries respectively. Execute the loop's bookkeeping
    // directly; the next collision test and the caller's return stay owned.
    std::size_t native_collision_step(unsigned pc,std::size_t budget) {
        if(pc==0x7e536cU || pc==0x7e6473U)
            return native_collision_filter(pc,budget);
        const bool ex=pc==0x7e6929U;
        if(!ex && pc!=0x7e5822U)return 0;
        auto& state=cpu.cpu_state;
        auto& r=state.regs;
        const auto status=cpu.GetStatusRegister();
        if(video_sync_polling || cpu.mode_emulation || (status&0x18U) ||
            state.data_segment_base!=0x7e0000U || !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned pointer=ex?0x1dacU:0x1a30U;
        const unsigned counter=pointer-2;
        const unsigned next=ex?0x6473U:0x536cU;
        const std::array<std::uint8_t,18> signature{
            0xc2,0x20,0xad,std::uint8_t(pointer),std::uint8_t(pointer>>8),
            0x18,0x69,0x0a,0x00,0xa8,0xce,std::uint8_t(counter),
            std::uint8_t(counter>>8),0xf0,0x03,0x4c,
            std::uint8_t(next),std::uint8_t(next>>8)};
        for(unsigned i=0;i<signature.size();++i)
            if(wram[(pc&0xffffU)+i]!=signature[i])return 0;
        const unsigned before=wram[pointer]|(unsigned(wram[pointer+1])<<8);
        const unsigned sum=before+10U;
        const unsigned count=((wram[counter]|(unsigned(wram[counter+1])<<8))-1U)&0xffffU;
        const unsigned steps=count?8U:7U;
        if(budget<steps)return 0;
        r.a.u16=std::uint16_t(sum);
        r.y.u16=std::uint16_t(sum);
        wram[counter]=std::uint8_t(count);
        wram[counter+1]=std::uint8_t(count>>8);
        const unsigned overflow=(~(before^10U)&(before^sum)&0x8000U)>>9;
        cpu.SetStatusRegister(std::uint8_t((status&0x1cU)|overflow|
            (sum>0xffffU?1U:0U)|(count?0U:2U)|((count&0x8000U)>>8)));
        state.ip=count?next:((pc+18U)&0xffffU);
        // Owned-core bus cycles: REP 2, LDA abs 5, CLC 2, ADC 3,
        // TAY 2, DEC abs 8, BEQ 2/3, and JMP abs 3 when not taken.
        state.cycle+=count?27U:25U;
        cpu.num_emulated_instructions+=steps;
        return steps;
    }

    // CHKCOLL0's common flag filters account for 7,400/6,173 entries.
    // SF1's long branches are BRL, while EX uses absolute JMP.
    std::size_t native_collision_filter(unsigned pc,std::size_t budget) {
        const bool ex=pc==0x7e6473U;
        auto& state=cpu.cpu_state;
        auto& r=state.regs;
        const auto status=cpu.GetStatusRegister();
        if(video_sync_polling || cpu.mode_emulation || (status&0x18U) ||
            r.d.u16 || state.data_segment_base!=0x7e0000U ||
            !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned pointer=ex?0x1dacU:0x1a30U;
        const unsigned hit=ex?0x1da6U:0x1a29U;
        const unsigned list=ex?0x31d0U:0x2f50U;
        const unsigned source=ex?0x76U:0x70U;
        const unsigned flag=ex?0x2dU:0x2eU;
        const std::array<std::uint8_t,39> signature{
            0xe2,0x20,0x8c,std::uint8_t(pointer),std::uint8_t(pointer>>8),
            0xbe,std::uint8_t(list),std::uint8_t(list>>8),
            0x9c,std::uint8_t(hit),std::uint8_t(hit>>8),0xc2,0x20,
            0xa4,std::uint8_t(source),0xb9,0x1d,0x00,0x29,0x80,0x00,
            0xf0,0x03,std::uint8_t(ex?0x4c:0x82),
            std::uint8_t(ex?0x29:0x9c),std::uint8_t(ex?0x69:0x04),
            0xb9,std::uint8_t(flag),0x00,0x35,std::uint8_t(flag),
            0x29,0xf8,0x00,0xf0,0x03,std::uint8_t(ex?0x4c:0x82),
            std::uint8_t(ex?0x29:0x8f),std::uint8_t(ex?0x69:0x04)};
        for(unsigned i=0;i<signature.size();++i)
            if(wram[(pc&0xffffU)+i]!=signature[i])return 0;
        const unsigned incoming=r.y.u16;
        // Read after the STY and STZ, including deliberately aliased data.
        const auto byte=[&](unsigned at)->unsigned {
            if(at==pointer)return incoming&255U;
            if(at==pointer+1)return incoming>>8;
            if(at==hit)return 0U;
            return wram[at];
        };
        const auto word=[&](unsigned at){return byte(at)|(byte(at+1)<<8);};
        const unsigned x=word(list+incoming),y=word(source);
        // AND direct,X uses bank-zero RAM, rather than DBR. Fall back for
        // MMIO/unmapped direct addresses; all mapped object records fit.
        if(x+flag+1U>=0x2000U)return 0;
        const auto crossed=[](unsigned base,unsigned index) {
            return ((base^(base+index))&0xff00U)?1U:0U;
        };
        unsigned a=word(y+0x1dU)&0x80U;
        unsigned cycles=30U+crossed(list,incoming)+crossed(0x1dU,y);
        unsigned steps=10U;
        bool reject=a!=0;
        // This owned core fetches BRL's three bytes without an internal
        // cycle, so BRL and JMP both cost three cycles here.
        if(reject)cycles+=5U;
        else {
            a=word(y+flag)&word(x+flag)&0xf8U;
            reject=a!=0;
            steps=reject?14U:13U;
            cycles+=16U+crossed(flag,y)+(x+flag>255U?1U:0U);
            cycles+=reject?5U:3U;
        }
        if(budget<steps)return 0;
        wram[pointer]=std::uint8_t(incoming);
        wram[pointer+1]=std::uint8_t(incoming>>8);
        wram[hit]=0;
        r.x.u16=std::uint16_t(x);r.y.u16=std::uint16_t(y);
        r.a.u16=std::uint16_t(a);
        cpu.SetStatusRegister(std::uint8_t((status&0x5dU)|
            (a?0U:2U)|((a&0x8000U)>>8)));
        state.ip=reject?(ex?0x6929U:0x5822U):((pc+39U)&0xffffU);
        state.cycle+=cycles;
        cpu.num_emulated_instructions+=steps;
        return steps;
    }
