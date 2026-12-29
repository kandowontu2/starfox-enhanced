    // STRATROU.ASM DO_STRAT_L .dostr: dispatch the chosen strategy through
    // the original synthetic long-call frame (5,515 SF1 / 6,318 EX hits).
    // The strategy and .estrat still execute normally.
    std::size_t native_strat_step(unsigned pc,std::size_t budget) {
        if(pc==0x1fd2a5U || pc==0x0ff513U)return native_strat_entry(pc,budget);
        if(pc==0x1fd2fcU || pc==0x0ff55bU)return native_strat_flags(pc,budget);
        if(pc==0x1fd33eU || pc==0x0ff59dU)return native_strat_pointer(pc,budget);
        if(pc==0x1fd36aU || pc==0x0ff5c9U || pc==0x1fd36fU || pc==0x0ff5ceU)
            return native_strat_return(pc,budget);
        const bool ex=pc==0x0ff5a8U;
        if(!ex && pc!=0x1fd349U)return 0;
        auto& state=cpu.cpu_state;
        auto& r=state.regs;
        const auto status=cpu.GetStatusRegister();
        if(budget<17U || video_sync_polling || cpu.mode_emulation ||
            (status&0x30U) || state.data_segment_base!=0x7e0000U ||
            !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned jump=ex?0x153cU:0x12cdU;
        const unsigned distance=ex?0x1815U:0x15acU;
        const unsigned continuation=ex?0xf5c9U:0xd36aU;
        const unsigned bank=ex?0x0fU:0x1fU;
        const std::array<std::uint8_t,33> signature{
            0x8d,std::uint8_t(jump),std::uint8_t(jump>>8),0xe2,0x20,
            0xa9,std::uint8_t(bank),0x48,0xc2,0x20,
            0xa9,std::uint8_t(continuation-1),std::uint8_t((continuation-1)>>8),
            0x48,0xe2,0x20,0xad,std::uint8_t(jump+2),std::uint8_t((jump+2)>>8),
            0x48,0xc2,0x20,0x9c,std::uint8_t(distance),std::uint8_t(distance>>8),
            0xad,std::uint8_t(jump),std::uint8_t(jump>>8),0x3a,0x48,0xe2,0x20,0x6b};
        for(unsigned i=0;i<signature.size();++i)
            if(read8(pc+i)!=signature[i])return 0;
        const unsigned stack=r.sp.u16;
        // Stack bank-zero writes must stay in WRAM and must not alias the
        // two live variables read between the original PHA instructions.
        if(stack<6U || stack>=0x2000U)return 0;
        const auto overlaps=[&](unsigned address,unsigned size) {
            return stack>=address && stack-5U<address+size;
        };
        if(overlaps(jump,3U) || overlaps(distance,2U))return 0;
        const unsigned target=r.a.u16;
        const unsigned target_bank=wram[jump+2];
        wram[jump]=std::uint8_t(target);
        wram[jump+1]=std::uint8_t(target>>8);
        // Preserve every pushed byte, including the temporary target frame
        // consumed by RTL. The surviving frame returns to .estrat.
        wram[stack]=std::uint8_t(bank);
        wram[stack-1]=std::uint8_t((continuation-1)>>8);
        wram[stack-2]=std::uint8_t(continuation-1);
        wram[stack-3]=std::uint8_t(target_bank);
        wram[distance]=0;wram[distance+1]=0;
        const unsigned decremented=(target-1U)&0xffffU;
        wram[stack-4]=std::uint8_t(decremented>>8);
        wram[stack-5]=std::uint8_t(decremented);
        r.sp.u16=std::uint16_t(stack-3U);
        r.a.u16=std::uint16_t(decremented);
        cpu.SetStatusRegister(std::uint8_t((status&0x5dU)|0x20U|
            (decremented?0U:2U)|((decremented&0x8000U)>>8)));
        state.code_segment_base=target_bank<<16;
        state.ip=target;
        state.cycle+=56U;
        cpu.num_emulated_instructions+=17U;
        return 17U;
    }

    // Entry through HP selection. SF1 snapshots world coordinates here;
    // EX deliberately omits those stores in its corresponding source.
    std::size_t native_strat_entry(unsigned pc,std::size_t budget) {
        const bool ex=pc==0x0ff513U;
        auto& state=cpu.cpu_state;auto& r=state.regs;
        const auto status=cpu.GetStatusRegister();
        if(video_sync_polling || cpu.mode_emulation || (status&0x10U) || r.d.u16 ||
            state.data_segment_base!=0x7e0000U || r.x.u16+0x30U>=0x2000U ||
            !r.sp.u16 || r.sp.u16>=0x2000U || !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned dummy=ex?0x1861U:0x15f6U,flag=ex?0x2dU:0x2eU;
        const unsigned object=ex?0x153aU:0x12c5U;
        std::array<std::uint8_t,42> signature{};unsigned size=0;
        const auto append=[&](std::initializer_list<std::uint8_t> bytes) {
            for(auto value:bytes)signature[size++]=value;
        };
        append({0x08,0xc2,0x30,0xec,std::uint8_t(dummy),std::uint8_t(dummy>>8),
            0xd0,0x03,std::uint8_t(ex?0x4c:0x82),std::uint8_t(ex?0xc9:0xba),
            std::uint8_t(ex?0xf5:0x00),0xb5,std::uint8_t(flag),0x29,0xfb,0xff,0x95,std::uint8_t(flag)});
        if(!ex)append({0xb5,0x0c,0x8d,0x9e,0x15,0xb5,0x0e,0x8d,0xa0,0x15,
            0xb5,0x10,0x8d,0xa2,0x15});
        append({0xe2,0x20,0x8e,std::uint8_t(object),std::uint8_t(object>>8),0xb5,0x2a,0xd0,0x2d});
        for(unsigned i=0;i<size;++i)if(read8(pc+i)!=signature[i])return 0;
        // Stage the few RAM stores so instruction-budget fallback is atomic,
        // while reads still observe aliases in their original order.
        std::array<std::pair<unsigned,std::uint8_t>,12> writes{};unsigned count=0;
        const auto byte=[&](unsigned address)->unsigned {
            for(unsigned i=count;i;--i)if(writes[i-1].first==address)return writes[i-1].second;
            return wram[address];
        };
        const auto word=[&](unsigned address){return byte(address)|(byte(address+1)<<8);};
        const auto store=[&](unsigned address,unsigned value) {
            writes[count++]={address,std::uint8_t(value)};
            writes[count++]={address+1,std::uint8_t(value>>8)};
        };
        writes[count++]={r.sp.u16,std::uint8_t(status)};
        const unsigned x=r.x.u16,other=word(dummy),difference=(x-other)&0xffffU;
        const bool is_dummy=x==other;
        unsigned a=r.a.u16,cycles=15U,steps=5U;
        unsigned flags=(status&0x4cU)|(x>=other?1U:0U)|
            (difference?0U:2U)|((difference&0x8000U)>>8);
        unsigned target=ex?0xf5c9U:0xd36aU;
        if(!is_dummy) {
            const auto extra=[&](unsigned offset){return x+offset>255U?1U:0U;};
            a=word(x+flag)&0xfffbU;store(x+flag,a);
            cycles=13U+13U+2U*extra(flag);
            if(!ex)for(unsigned offset:{0x0cU,0x0eU,0x10U}) {
                a=word(x+offset);store(0x159eU+offset-0x0cU,a);
                cycles+=10U+extra(offset);
            }
            store(object,x);a=(a&0xff00U)|byte(x+0x2aU);
            cycles+=13U+extra(0x2aU)+((a&255U)?1U:0U);
            steps=ex?11U:17U;
            flags=(flags&0x4dU)|0x20U|((a&255U)?0U:2U)|(a&0x80U);
            target=((pc+size+((a&255U)?0x2dU:0U))&0xffffU);
        }
        if(budget<steps)return 0;
        for(unsigned i=0;i<count;++i)wram[writes[i].first]=writes[i].second;
        --r.sp.u16;r.a.u16=std::uint16_t(a);
        cpu.SetStatusRegister(std::uint8_t(flags));state.ip=target;
        state.cycle+=cycles;cpu.num_emulated_instructions+=steps;
        return steps;
    }

    // .nes: clear nuked, then select collision/end-collision/normal strategy.
    // A non-null collision path resumes its original pointer-selection code.
    std::size_t native_strat_flags(unsigned pc,std::size_t budget) {
        auto& state=cpu.cpu_state;auto& r=state.regs;
        const auto status=cpu.GetStatusRegister();const unsigned x=r.x.u16;
        if(video_sync_polling || cpu.mode_emulation || (status&0x30U)!=0x20U ||
            r.d.u16 || state.data_segment_base!=0x7e0000U || x+0x1fU>=0x2000U ||
            !cpu.breakpoints.empty() || state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        constexpr std::array<std::uint8_t,12> first{0xb5,0x09,0x29,0xef,0x95,0x09,0xb5,0x1d,0x29,0x80,0xf0,0x19};
        constexpr std::array<std::uint8_t,6> second{0xb5,0x1e,0x29,0x02,0xf0,0x17};
        for(unsigned i=0;i<first.size();++i)if(read8(pc+i)!=first[i])return 0;
        for(unsigned i=0;i<second.size();++i)if(read8(pc+37U+i)!=second[i])return 0;
        unsigned a=wram[x+0x1dU]&0x80U;
        unsigned cycles=18U+2U*(x+9U>255U)+(x+0x1dU>255U),steps=6U,target=pc+12U;
        if(!a) {
            a=wram[x+0x1eU]&2U;steps=9U;
            cycles+=9U+(x+0x1eU>255U)+(a?0U:1U);
            target=pc+(a?43U:66U);
        }
        if(budget<steps)return 0;
        wram[x+9U]&=0xefU;r.a.u16=std::uint16_t((r.a.u16&0xff00U)|a);
        cpu.SetStatusRegister(std::uint8_t((status&0x7dU)|(a?0U:2U)|(a&0x80U)));
        state.ip=target&0xffffU;state.cycle+=cycles;cpu.num_emulated_instructions+=steps;
        return steps;
    }

    // .ns: read the normal strategy's bank and offset, preserving the empty
    // strategy branch to .strad and the original .dostr dispatch boundary.
    std::size_t native_strat_pointer(unsigned pc,std::size_t budget) {
        const bool ex=pc==0x0ff59dU;
        auto& state=cpu.cpu_state;auto& r=state.regs;
        const auto status=cpu.GetStatusRegister();const unsigned x=r.x.u16;
        if(budget<5U || video_sync_polling || cpu.mode_emulation ||
            (status&0x30U)!=0x20U || r.d.u16 || x+0x19U>=0x2000U ||
            state.data_segment_base!=0x7e0000U || !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned jump=ex?0x153cU:0x12cdU;
        const std::array<std::uint8_t,11> signature{0xb5,0x18,0x8d,std::uint8_t(jump+2),
            std::uint8_t((jump+2)>>8),0xc2,0x20,0xb5,0x16,0xf0,0x26};
        for(unsigned i=0;i<signature.size();++i)if(read8(pc+i)!=signature[i])return 0;
        const unsigned bank=wram[x+0x18U];
        const auto byte=[&](unsigned address)->unsigned{return address==jump+2U?bank:wram[address];};
        const unsigned target=byte(x+0x16U)|(byte(x+0x17U)<<8);
        wram[jump+2]=std::uint8_t(bank);r.a.u16=std::uint16_t(target);
        cpu.SetStatusRegister(std::uint8_t((status&0x5dU)|(target?0U:2U)|((target&0x8000U)>>8)));
        state.ip=(pc+(target?11U:49U))&0xffffU;
        state.cycle+=17U+(x+0x18U>255U)+(x+0x16U>255U)+(target?0U:1U);
        cpu.num_emulated_instructions+=5U;return 5U;
    }

    // Both STRATROU.ASM versions end .estrat with SEP / LDA strat_valid /
    // PLP / RTL. Empty strategies enter .strad at the final PLP instead.
    std::size_t native_strat_return(unsigned pc,std::size_t budget) {
        const bool full=pc==0x1fd36aU || pc==0x0ff5c9U;
        const bool ex=pc==0x0ff5c9U || pc==0x0ff5ceU;
        const unsigned steps=full?4U:2U;
        auto& state=cpu.cpu_state;auto& r=state.regs;
        const unsigned stack=r.sp.u16;
        if(budget<steps || video_sync_polling || cpu.mode_emulation ||
            stack+4U>=0x2000U || (full && state.data_segment_base!=0x7e0000U) ||
            !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned valid=ex?0x17b7U:0x1554U;
        if(full) {
            const std::array<std::uint8_t,7> signature{0xe2,0x20,0xad,
                std::uint8_t(valid),std::uint8_t(valid>>8),0x28,0x6b};
            for(unsigned i=0;i<signature.size();++i)if(read8(pc+i)!=signature[i])return 0;
        } else if(read8(pc)!=0x28 || read8(pc+1)!=0x6b)return 0;
        const auto restored=wram[stack+1U];
        const unsigned target=wram[stack+2U]|(unsigned(wram[stack+3U])<<8);
        const unsigned bank=wram[stack+4U];
        if(full)r.a.u16=std::uint16_t((r.a.u16&0xff00U)|wram[valid]);
        r.sp.u16=std::uint16_t(stack+4U);
        // SetStatusRegister also restores dispatch width and truncates X/Y
        // exactly when PLP changes the index registers to eight bits.
        cpu.SetStatusRegister(restored);
        state.ip=target+1U;state.code_segment_base=bank<<16;
        state.cycle+=full?16U:10U;cpu.num_emulated_instructions+=steps;
        return steps;
    }
