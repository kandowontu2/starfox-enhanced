        // Differential CHKCOLLNXT coverage: the relocated copy bypasses the
        // native entry guard, while both copies share the JMP destination.
        for(unsigned pc:{0x7e5822U,0x7e6929U}) {
            const unsigned pointer=pc==0x7e6929U?0x1dacU:0x1a30U;
            const unsigned counter=pointer-2;
            const unsigned next=pc==0x7e6929U?0x6473U:0x536cU;
            const std::array<std::uint8_t,21> block{
                0xc2,0x20,0xad,std::uint8_t(pointer),std::uint8_t(pointer>>8),
                0x18,0x69,0x0a,0x00,0xa8,0xce,std::uint8_t(counter),
                std::uint8_t(counter>>8),0xf0,0x03,0x4c,
                std::uint8_t(next),std::uint8_t(next>>8),0xe2,0x20,0x6b};
            for(unsigned status:{0x04U,0xe5U,0x25U})
            for(unsigned before:{0U,0x7ff6U,0xfff8U,0xfffcU})
            for(unsigned count:{0U,1U,2U,0x8001U}) {
                std::array<std::uint64_t,11> expected{};
                for(unsigned delta:{256U,0U}) {
                    starfox::simulation::Wdc65816 test{rom};
                    test.write_bytes(pc+delta,block);
                    test.write8(0x7e0000U+next,0x6b);
                    test.write8(0x7e0000U+pointer,std::uint8_t(before));
                    test.write8(0x7e0001U+pointer,std::uint8_t(before>>8));
                    test.write8(0x7e0000U+counter,std::uint8_t(count));
                    test.write8(0x7e0001U+counter,std::uint8_t(count>>8));
                    starfox::simulation::Wdc65816Registers r;
                    r.status=std::uint8_t(status);r.data_bank=0x7e;
                    r.a=0xdead;r.x=0xabcd;r.y=0x1357;
                    const auto steps=test.call_long(pc+delta,r);
                    const std::array<std::uint64_t,11> actual{
                        test.source_cpu_cycles(),steps,r.a,r.x,r.y,r.status,
                        r.stack,r.direct,r.data_bank,
                        test.read8(0x7e0000U+counter),test.read8(0x7e0001U+counter)};
                    if(delta)expected=actual;
                    if(expected!=actual) {
                        for(auto n:expected)std::cerr<<n<<" ";
                        std::cerr<<" vs ";
                        for(auto n:actual)std::cerr<<n<<" ";
                        std::cerr<<"classic_collision_native\n";
                    }
                    require(expected==actual);
                }
            }
        }
        for(unsigned pc:{0x7e536cU,0x7e6473U}) {
            const bool ex=pc==0x7e6473U;
            const unsigned pointer=ex?0x1dacU:0x1a30U;
            const unsigned hit=ex?0x1da6U:0x1a29U;
            const unsigned list=ex?0x31d0U:0x2f50U;
            const unsigned source=ex?0x76U:0x70U;
            const unsigned flag=ex?0x2dU:0x2eU;
            const unsigned target=ex?0x7e6929U:0x7e5822U;
            const std::array<std::uint8_t,40> block{
                0xe2,0x20,0x8c,std::uint8_t(pointer),std::uint8_t(pointer>>8),
                0xbe,std::uint8_t(list),std::uint8_t(list>>8),
                0x9c,std::uint8_t(hit),std::uint8_t(hit>>8),0xc2,0x20,
                0xa4,std::uint8_t(source),0xb9,0x1d,0x00,0x29,0x80,0x00,
                0xf0,0x03,std::uint8_t(ex?0x4c:0x82),
                std::uint8_t(ex?0x29:0x9c),std::uint8_t(ex?0x69:0x04),
                0xb9,std::uint8_t(flag),0x00,0x35,std::uint8_t(flag),
                0x29,0xf8,0x00,0xf0,0x03,std::uint8_t(ex?0x4c:0x82),
                std::uint8_t(ex?0x29:0x8f),std::uint8_t(ex?0x69:0x04),0x6b};
            for(unsigned status:{0x04U,0xe5U})
            for(unsigned path:{0U,1U,2U})
            for(unsigned incoming:{0U,0xfaU,0x100U})
            for(unsigned x:{0x20U,0x300U})
            for(unsigned y:{0x20U,0x500U}) {
                std::array<std::uint64_t,14> expected{};
                for(unsigned delta:{256U,0U}) {
                    starfox::simulation::Wdc65816 test{rom};
                    test.write_bytes(pc+delta,block);
                    test.write8(target+(ex?0U:delta),0x6b);
                    const auto word=[&](unsigned at,unsigned value) {
                        test.write8(0x7e0000U+at,std::uint8_t(value));
                        test.write8(0x7e0001U+at,std::uint8_t(value>>8));
                    };
                    word(list+incoming,x);word(source,y);
                    word(y+0x1dU,path==0?0x80U:0U);
                    word(y+flag,path==1?0xf8U:0U);
                    word(x+flag,path==1?0xf8U:0U);
                    test.write8(0x7e0000U+hit,0x91);
                    test.write8(0x7e0001U+hit,0x39);
                    starfox::simulation::Wdc65816Registers r;
                    r.status=std::uint8_t(status);r.data_bank=0x7e;
                    r.a=0xdead;r.x=0xbeef;r.y=std::uint16_t(incoming);
                    const auto steps=test.call_long(pc+delta,r);
                    const std::array<std::uint64_t,14> actual{
                        test.source_cpu_cycles(),steps,r.a,r.x,r.y,r.status,
                        r.stack,r.direct,r.data_bank,test.read8(0x7e0000U+hit),
                        test.read8(0x7e0001U+hit),test.read8(0x7e0000U+pointer),
                        test.read8(0x7e0001U+pointer),test.read8(0x7e0000U+source)};
                    if(delta)expected=actual;
                    if(expected!=actual) {
                        std::cerr<<"filter "<<std::hex<<pc<<" "<<status<<" "<<path<<" "<<incoming<<" "<<x<<" "<<y<<std::dec<<"\n";
                        for(auto n:expected)std::cerr<<n<<" ";
                        std::cerr<<" vs ";
                        for(auto n:actual)std::cerr<<n<<" ";
                        std::cerr<<"classic_collision_filter\n";
                    }
                    require(expected==actual);
                }
            }
        }
