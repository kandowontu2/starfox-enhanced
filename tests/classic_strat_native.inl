        // Compare strategy dispatch with a relocated owned-core copy,
        // including the consumed target frame's six stack bytes.
        for(unsigned pc:{0x1fd349U,0x0ff5a8U}) {
            const bool ex=pc==0x0ff5a8U;
            const unsigned jump=ex?0x153cU:0x12cdU;
            const unsigned distance=ex?0x1815U:0x15acU;
            const unsigned continuation=ex?0xf5c9U:0xd36aU;
            const unsigned bank=pc>>16;
            const std::array<std::uint8_t,33> block{
                0x8d,std::uint8_t(jump),std::uint8_t(jump>>8),0xe2,0x20,
                0xa9,std::uint8_t(bank),0x48,0xc2,0x20,
                0xa9,std::uint8_t(continuation-1),std::uint8_t((continuation-1)>>8),
                0x48,0xe2,0x20,0xad,std::uint8_t(jump+2),std::uint8_t((jump+2)>>8),
                0x48,0xc2,0x20,0x9c,std::uint8_t(distance),std::uint8_t(distance>>8),
                0xad,std::uint8_t(jump),std::uint8_t(jump>>8),0x3a,0x48,0xe2,0x20,0x6b};
            std::vector<std::uint8_t> code(0x100000);
            const unsigned offset=bank*32768U+(pc&32767U);
            for(unsigned delta:{0U,256U})
                std::copy(block.begin(),block.end(),code.begin()+offset+delta);
            code[bank*32768U+(continuation&32767U)]=0x6b;
            starfox::assets::RomImage image{std::move(code)};
            for(unsigned target:{1U,0x7400U,0x8000U,0xffffU})
            for(unsigned status:{0x04U,0xc5U,0x0dU})
            for(unsigned direct:{0U,0x100U}) {
                std::array<std::uint64_t,11> expected{};
                std::array<std::uint8_t,16> expected_stack{};
                for(unsigned delta:{256U,0U}) {
                    starfox::simulation::Wdc65816 test{image};
                    test.write8(0x7e0000U+target,0x6b);
                    test.write8(0x7e0000U+jump+2,0x7e);
                    test.write8(0x7e0000U+distance,0x91);
                    test.write8(0x7e0001U+distance,0x39);
                    for(unsigned i=0;i<16;++i)test.write8(0x1efU+i,0x57);
                    starfox::simulation::Wdc65816Registers r;
                    r.a=std::uint16_t(target);r.x=0xabcd;r.y=0x1357;
                    r.status=std::uint8_t(status);r.data_bank=0x7e;r.direct=std::uint16_t(direct);
                    const auto steps=test.call_long(pc+delta,r);
                    const std::array<std::uint64_t,11> actual{
                        test.source_cpu_cycles(),steps,r.a,r.x,r.y,r.status,r.stack,
                        test.read8(0x7e0000U+jump),test.read8(0x7e0001U+jump),
                        test.read8(0x7e0000U+distance),test.read8(0x7e0001U+distance)};
                    std::array<std::uint8_t,16> stack_bytes{};
                    for(unsigned i=0;i<16;++i)stack_bytes[i]=test.read8(0x1efU+i);
                    if(delta){expected=actual;expected_stack=stack_bytes;}
                    require(expected==actual && expected_stack==stack_bytes);
                }
            }
        }
        // The wrapper saves arbitrary caller flags, changes both widths,
        // and enters the actual .estrat/.strad PC through JML.
        for(bool ex:{false,true})for(bool full:{false,true}) {
            const unsigned bank=ex?0x0fU:0x1fU;
            const unsigned pc=ex?(full?0x0ff5c9U:0x0ff5ceU):
                (full?0x1fd36aU:0x1fd36fU);
            const unsigned valid=ex?0x17b7U:0x1554U;
            for(unsigned mode:{0U,0x20U,0x30U}) {
                std::vector<std::uint8_t> code(0x100000);
                for(unsigned delta:{0U,256U}) {
                    const unsigned offset=bank*32768U+(pc&32767U)+delta;
                    if(full) {
                        const std::array<std::uint8_t,7> tail{0xe2,0x20,0xad,
                            std::uint8_t(valid),std::uint8_t(valid>>8),0x28,0x6b};
                        std::copy(tail.begin(),tail.end(),code.begin()+offset);
                    } else {code[offset]=0x28;code[offset+1]=0x6b;}
                    std::vector<std::uint8_t> wrapper{0x08,0xc2,0x30,
                        0xa9,0x11,0x99,0xa2,0xcd,0xab,0xa0,0x57,0x13};
                    if(mode)wrapper.insert(wrapper.end(),{0xe2,std::uint8_t(mode)});
                    wrapper.insert(wrapper.end(),{0x5c,std::uint8_t(pc+delta),
                        std::uint8_t((pc+delta)>>8),std::uint8_t(bank)});
                    std::copy(wrapper.begin(),wrapper.end(),code.begin()+bank*32768U+delta);
                }
                starfox::assets::RomImage image{std::move(code)};
                for(unsigned saved:{0x04U,0x25U,0x35U,0xd6U,0xfdU})
                for(unsigned value:{0U,0x7fU,0x80U}) {
                    std::array<std::uint64_t,9> expected{};
                    std::array<std::uint8_t,16> expected_stack{};
                    for(unsigned delta:{256U,0U}) {
                        starfox::simulation::Wdc65816 test{image};
                        test.write8(0x7e0000U+valid,std::uint8_t(value));
                        starfox::simulation::Wdc65816Registers r;
                        r.a=0x1234;r.x=0x4567;r.y=0x89ab;r.direct=0x100;
                        r.status=std::uint8_t(saved);r.data_bank=0x7e;
                        const auto steps=test.call_long((bank<<16)+0x8000U+delta,r);
                        const std::array<std::uint64_t,9> actual{
                            test.source_cpu_cycles(),steps,r.a,r.x,r.y,r.status,r.stack,r.direct,r.data_bank};
                        std::array<std::uint8_t,16> stack{};
                        for(unsigned i=0;i<stack.size();++i)stack[i]=test.read8(0x1efU+i);
                        if(delta){expected=actual;expected_stack=stack;}
                        require(expected==actual && expected_stack==stack);
                    }
                }
            }
        }
        // Entry, flag selection and normal-pointer setup use the same
        // relocated-core comparison, with return stubs at every exit.
        for(bool ex:{false,true})for(unsigned part:{0U,1U,2U}) {
            const unsigned bank=ex?0x0fU:0x1fU;
            const unsigned pc=part==0?(ex?0x0ff513U:0x1fd2a5U):
                part==1?(ex?0x0ff55bU:0x1fd2fcU):(ex?0x0ff59dU:0x1fd33eU);
            const unsigned dummy=ex?0x1861U:0x15f6U,flag=ex?0x2dU:0x2eU;
            const unsigned object=ex?0x153aU:0x12c5U,jump=ex?0x153cU:0x12cdU;
            std::vector<std::uint8_t> block;
            if(part==0) {
                block={0x08,0xc2,0x30,0xec,std::uint8_t(dummy),std::uint8_t(dummy>>8),
                    0xd0,0x03,std::uint8_t(ex?0x4c:0x82),std::uint8_t(ex?0xc9:0xba),
                    std::uint8_t(ex?0xf5:0),0xb5,std::uint8_t(flag),0x29,0xfb,0xff,0x95,std::uint8_t(flag)};
                if(!ex)block.insert(block.end(),{0xb5,0x0c,0x8d,0x9e,0x15,0xb5,0x0e,
                    0x8d,0xa0,0x15,0xb5,0x10,0x8d,0xa2,0x15});
                block.insert(block.end(),{0xe2,0x20,0x8e,std::uint8_t(object),
                    std::uint8_t(object>>8),0xb5,0x2a,0xd0,0x2d});
            } else if(part==1) {
                block.resize(43U,0xea);
                const std::array<std::uint8_t,12> first{0xb5,0x09,0x29,0xef,0x95,0x09,0xb5,0x1d,0x29,0x80,0xf0,0x19};
                const std::array<std::uint8_t,6> second{0xb5,0x1e,0x29,0x02,0xf0,0x17};
                std::copy(first.begin(),first.end(),block.begin());
                std::copy(second.begin(),second.end(),block.begin()+37U);
                block[12]=0x6b;
            } else block={0xb5,0x18,0x8d,std::uint8_t(jump+2),std::uint8_t((jump+2)>>8),
                0xc2,0x20,0xb5,0x16,0xf0,0x26};
            std::vector<std::uint8_t> code(0x100000);
            const auto offset=[&](unsigned address){return bank*32768U+(address&32767U);};
            for(unsigned delta:{0U,256U}) {
                std::copy(block.begin(),block.end(),code.begin()+offset(pc+delta));
                const auto stop=[&](unsigned address) {
                    if(part==0)code[offset(address++)]=0x28; // consume entry PHP
                    code[offset(address)]=0x6b;
                };
                if(part==0) {
                    stop(pc+delta+unsigned(block.size()));
                    stop(pc+delta+unsigned(block.size())+0x2dU);
                    stop((bank<<16)|(ex?0xf5c9U:0xd36aU)+(ex?0U:delta));
                } else if(part==1) {stop(pc+delta+43U);stop(pc+delta+66U);}
                else {stop(pc+delta+11U);stop(pc+delta+49U);}
            }
            starfox::assets::RomImage image{std::move(code)};
            for(unsigned x:{0x20U,0xe8U,0x300U})
            for(unsigned mode:{0U,1U,2U})
            for(unsigned status:{0x24U,0xc5U}) {
                std::vector<std::uint64_t> expected;
                for(unsigned delta:{256U,0U}) {
                    starfox::simulation::Wdc65816 test{image};
                    const auto word=[&](unsigned address,unsigned value) {
                        test.write8(0x7e0000U+address,std::uint8_t(value));
                        test.write8(0x7e0001U+address,std::uint8_t(value>>8));
                    };
                    word(dummy,mode==0?x:mode==1?x+1U:x-1U);
                    word(x+flag,0xffffU);word(x+0x0cU,0x8001U);
                    word(x+0x0eU,0xffffU);word(x+0x10U,0x7f12U);
                    test.write8(0x7e0000U+x+0x2aU,mode==1?0U:0x80U);
                    test.write8(0x7e0000U+x+9U,0xff);
                    test.write8(0x7e0000U+x+0x1dU,mode==0?0x80:0);
                    test.write8(0x7e0000U+x+0x1eU,mode==1?2:0);
                    word(x+0x16U,mode==0?0U:mode==1?1U:0x8000U);
                    test.write8(0x7e0000U+x+0x18U,0x7f);
                    starfox::simulation::Wdc65816Registers r;
                    r.a=0x9911;r.x=std::uint16_t(x);r.y=0xabcd;r.data_bank=0x7e;
                    r.status=std::uint8_t(part==0?status:(status|0x20U));
                    const auto steps=test.call_long(pc+delta,r);
                    std::vector<std::uint64_t> actual{
                        test.source_cpu_cycles(),steps,r.a,r.x,r.y,r.status,r.stack,r.direct,r.data_bank};
                    for(unsigned address:{x+flag,x+flag+1U,x+9U,object,object+1U,jump+2U,
                        0x159eU,0x159fU,0x15a0U,0x15a1U,0x15a2U,0x15a3U})
                        actual.push_back(test.read8(0x7e0000U+address));
                    for(unsigned address=0x1efU;address<0x200U;++address)
                        actual.push_back(test.read8(address));
                    if(delta)expected=actual;
                    if(expected!=actual) {
                        std::cerr<<"strat part "<<part<<" ex "<<ex<<" x "<<x<<" mode "<<mode<<"\n";
                        for(auto value:expected)std::cerr<<value<<" ";std::cerr<<" vs ";
                        for(auto value:actual)std::cerr<<value<<" ";std::cerr<<"\n";
                    }
                    require(expected==actual);
                }
            }
        }
