    // PATH/PATHKERN.ASM _paddalvaroffset, after PHP and before PLP.
    // Keep the stack instructions as separate guarded instruction steps so
    // every stack bus access and the caller's status restoration stay exact.
    std::size_t native_sf2_step(unsigned pc,std::uint64_t slice_start,
        std::size_t budget,std::span<const std::uint32_t> stops) {
        if(pc<0x7fca0cU || pc>0x7fcb48U)return 0;
        auto& state=cpu.cpu_state;
        const auto status=cpu.GetStatusRegister();
        // PATHKERN _padd2..17 advances the path PC in an alien's direct-page
        // record. Leave the concluding JMP as a separate instruction; stores use
        // bank-zero WRAM and cannot alter the running bank-$7f routine.
        unsigned advance=0;
        switch(pc) {
        case 0x7fca0c:advance=17;break;
        case 0x7fca1d:advance=16;break;
        case 0x7fca2e:advance=14;break;
        case 0x7fca3f:advance=13;break;
        case 0x7fca50:advance=9;break;
        case 0x7fca61:advance=8;break;
        case 0x7fca72:advance=7;break;
        case 0x7fca83:advance=6;break;
        case 0x7fca94:advance=5;break;
        case 0x7fcaa9:advance=4;break;
        case 0x7fcabe:advance=3;break;
        case 0x7fcad3:advance=2;break;
        default:break;
        }
        if(advance) {
            const auto x=state.regs.x.u16;
            if((status&0x18) || state.regs.d.u16 || x>0x1fd3U ||
                !cpu.breakpoints.empty() ||
                state.pending_interrupts.load(std::memory_order_relaxed))return 0;
            const std::array<std::uint8_t,14> code{0xe2,0x20,0xc2,0x20,
                0xb5,0x2b,0x18,0x69,std::uint8_t(advance),0,0x95,0x2b,0xe2,0x20};
            if(!std::equal(code.begin(),code.end(),wram.begin()+(pc-0x7e0000U)) ||
                std::any_of(stops.begin(),stops.end(),[&](auto at){
                    return at>pc && at<pc+code.size();
                }))return 0;
            // Match the source core's two-cycle REP/SEP and its additional
            // direct-page indexed cycle when the index crosses page zero.
            const unsigned cycles=21U+2U*(x+0x2bU>255U);
            const auto boundary=std::min<std::uint64_t>({next_video_irq,
                source_next_scanline*228U,slice_start+source_slice_cycles});
            if(budget<7 || state.cycle>=boundary || cycles>boundary-state.cycle)return 0;
            const unsigned left=read_wram16(x+0x2bU),sum=left+advance;
            const auto result=std::uint16_t(sum);
            wram[x+0x2bU]=std::uint8_t(result);
            wram[x+0x2cU]=std::uint8_t(result>>8);
            state.regs.a.u16=result;
            cpu.SetStatusRegister((status&0x1cU)|0x20U|((result&0x8000U)>>8)|
                (result?0U:2U)|(sum>0xffffU?1U:0U)|
                ((~(left^advance)&(left^sum)&0x8000U)?0x40U:0U));
            state.ip+=code.size();
            state.cycle+=cycles;
            cpu.num_emulated_instructions+=7;
            return 7;
        }
        if(pc!=0x7fcb48U)return 0;
        if((status&0x18) || state.data_segment_base!=0x7e0000U ||
            !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        constexpr std::array<std::uint8_t,22> signature{
            0xc2,0x20,0x8e,0x9b,0x16,0x29,0xff,0x00,0x89,0x80,0x00,
            0xf0,0x04,0x18,0x69,0x41,0x1c,0x18,0x6d,0x9b,0x16,0xa8};
        if(!std::equal(signature.begin(),signature.end(),wram.begin()+0x1cb48) ||
            std::any_of(stops.begin(),stops.end(),[&](auto at){
                return at>pc && at<pc+signature.size();
            }))return 0;
        const unsigned value=state.regs.a.u16&255U;
        const bool extended=(value&128U)!=0;
        const unsigned steps=extended?10U:8U,cycles=extended?29U:25U;
        const auto boundary=std::min<std::uint64_t>({next_video_irq,
            source_next_scanline*228U,slice_start+source_slice_cycles});
        if(budget<steps || state.cycle>=boundary || cycles>boundary-state.cycle)return 0;
        const unsigned left=value+(extended?0x1c41U:0U);
        const unsigned right=state.regs.x.u16,sum=left+right;
        const auto result=std::uint16_t(sum);
        wram[0x169b]=std::uint8_t(right);
        wram[0x169c]=std::uint8_t(right>>8);
        state.regs.a.u16=result;
        state.regs.y.u16=result;
        cpu.SetStatusRegister((status&0x1cU)|((result&0x8000U)>>8)|
            (result?0U:2U)|(sum>0xffffU?1U:0U)|
            ((~(left^right)&(left^sum)&0x8000U)?0x40U:0U));
        state.ip+=signature.size();
        state.cycle+=cycles;
        cpu.num_emulated_instructions+=steps;
        return steps;
    }
