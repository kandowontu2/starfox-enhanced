        // Compare pm.strat2 with a relocated copy including zero-command escape.
        for(bool tail:{false,true})for(unsigned value:{0U,128U,255U}) {
            std::array<std::uint64_t,10> reference{};
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{rom};
                const auto pc=(tail?0x7f7eacU:0x7f7e87U)+delta;
                constexpr std::array<std::uint8_t,22> command{0x8f,0x3a,0x30,0,0xa7,0xef,0xf0,0x22,
                    0x8d,0xef,0x18,0xa5,0x58,0x09,0x10,0x85,0x58,0x8f,0x3a,0x30,0,0x6b};
                constexpr std::array<std::uint8_t,5> dispatch{0x48,0xe2,0x20,0xbb,0x60};
                if(tail)test.write_bytes(pc,dispatch);else test.write_bytes(pc,command);
                test.write8(pc+42,0x6b);test.write8(0x7fa321,0x6b);
                test.write8(0xef,0);test.write8(0xf0,0x15);test.write8(0xf1,0x7e);
                test.write8(0x1500,value);test.write8(0x58,value);
                test.set_video_sync_polling(true);test.set_source_slice_cycles(228);
                starfox::simulation::Wdc65816Registers r;
                r.a=0xa320;r.x=0x443;r.y=value<<8;r.data_bank=0x7e;r.status=tail?0x45:0x65;
                const auto result=test.begin_long_task(pc,r,{});
                const std::array<std::uint64_t,10> actual{test.source_cpu_cycles(),result.instructions,
                    r.x,r.y,r.status,r.a,test.read8(0x18ef),test.read8(0x303a),test.read8(0x58),
                    test.read16(r.stack-4)};
                if(delta)reference=actual;
                require(result.returned && reference==actual);
            }
        }
        // Exercise all command-advance entry points, page-zero timing and ADC
        // carry/overflow, with a relocated reference and mid-block stops.
        for(const auto entry:std::array<std::array<unsigned,2>,12>{{
            {0x7fca0cU,17U},{0x7fca1dU,16U},{0x7fca2eU,14U},{0x7fca3fU,13U},
            {0x7fca50U,9U},{0x7fca61U,8U},{0x7fca72U,7U},{0x7fca83U,6U},
            {0x7fca94U,5U},{0x7fcaa9U,4U},{0x7fcabeU,3U},{0x7fcad3U,2U}}})
        for(unsigned slice:{7U,23U,228U})for(unsigned x:{0U,0xd4U,0xd5U,0x443U})
        for(unsigned left:{0U,0x7fffU,0xffffU})for(unsigned stop:{6U,14U}) {
            std::vector<std::array<std::uint64_t,10>> reference;
            for(unsigned delta:{0x800U,0U}) {
                starfox::simulation::Wdc65816 test{rom};
                const auto pc=entry[0]+delta;
                const std::array<std::uint8_t,15> code{0xe2,0x20,0xc2,0x20,
                    0xb5,0x2b,0x18,0x69,std::uint8_t(entry[1]),0,0x95,0x2b,0xe2,0x20,0x6b};
                test.write_bytes(pc,code);
                test.write8(x+0x2bU,std::uint8_t(left));
                test.write8(x+0x2cU,std::uint8_t(left>>8));
                test.set_video_sync_polling(true);
                test.set_source_slice_cycles(slice);
                starfox::simulation::Wdc65816Registers r;
                r.a=0x9abc;r.x=std::uint16_t(x);r.y=0x9abc;r.status=0xc5;
                const std::array stops{pc+stop};
                auto result=test.begin_long_task(pc,r,stops);
                unsigned tick=0;
                for(;;) {
                    const std::array<std::uint64_t,10> actual{
                        test.source_cpu_cycles(),result.instructions,r.a,r.x,r.y,
                        r.status,r.stack,test.read16(x+0x2bU),result.returned,
                        result.stop_address>=pc && result.stop_address<pc+code.size()?
                            result.stop_address-pc:result.stop_address};
                    if(delta)reference.push_back(actual);
                    require(tick<reference.size() && reference[tick++]==actual);
                    if(result.returned)break;
                    result=test.resume_task(r,stops);
                }
                require(tick==reference.size());
            }
        }
        // Relocation disables the address-specific native path. Compare every
        // host slice and the state immediately before PLP, including ADC flags.
        for(unsigned slice:{7U,29U,228U})for(unsigned value:{0U,127U,128U,255U})
        for(unsigned x:{0U,0x7fc0U,0xffffU})for(unsigned stop:{9U,23U}) {
            std::vector<std::array<std::uint64_t,10>> reference;
            for(unsigned delta:{256U,0U}) {
                starfox::simulation::Wdc65816 test{rom};
                constexpr std::array<std::uint8_t,25> code{
                    0x08,0xc2,0x20,0x8e,0x9b,0x16,0x29,0xff,0x00,0x89,0x80,0x00,
                    0xf0,0x04,0x18,0x69,0x41,0x1c,0x18,0x6d,0x9b,0x16,0xa8,0x28,0x60};
                const auto pc=0x7fcb47U+delta;
                test.write_bytes(pc,code);
                test.set_video_sync_polling(true);
                test.set_source_slice_cycles(slice);
                starfox::simulation::Wdc65816Registers r;
                r.a=std::uint16_t(0xc300U|value);r.x=std::uint16_t(x);
                r.y=0x9abc;r.status=0xe5;r.data_bank=0x7e;
                const std::array stops{pc+stop};
                auto result=test.begin_near_task(pc,r,stops);
                unsigned tick=0;
                for(;;) {
                    const std::array<std::uint64_t,10> actual{
                        test.source_cpu_cycles(),result.instructions,r.a,r.x,r.y,
                        r.status,r.stack,test.read16(0x169b),result.returned,
                        result.stop_address>=pc && result.stop_address<pc+code.size()?result.stop_address-pc:result.stop_address};
                    if(delta)reference.push_back(actual);
                    if(reference.at(tick)!=actual) {
                        for(auto n:reference.at(tick))std::cerr<<n<<" ";
                        std::cerr<<" vs ";
                        for(auto n:actual)std::cerr<<n<<" ";
                        std::cerr<<"sf2_native_steps\n";
                    }
                    require(tick<reference.size() && reference[tick++]==actual);
                    if(result.returned)break;
                    result=test.resume_task(r,stops);
                }
                require(tick==reference.size());
            }
        }
