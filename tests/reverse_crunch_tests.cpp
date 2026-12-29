#include "starfox/assets/reverse_crunch.hpp"
#include "starfox/assets/decrunch.hpp"
#include "starfox/simulation/superfx.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value,const char* reason) { if (!value) throw std::runtime_error(reason); }
}
int main(int argc,char** argv) {
    using namespace starfox::assets;
    try {
        for (const auto size : {1U,2U,3U,4U,31U,32U,255U,256U,513U,8192U,16384U,65520U}) {
            std::vector<std::uint8_t> input(size);
            for (unsigned i=0;i<size;++i) input[i]=static_cast<std::uint8_t>(i*37U ^ (i>>8));
            const auto packed=crunch_reverse_literals(input);
            require(packed.size()<=input.size()+15,"Reverse stream exceeded literal bound");
            std::vector<std::uint8_t> bytes(131072);
            constexpr unsigned start=4096;
            std::copy(packed.begin(),packed.end(),bytes.begin()+start);
            const auto end=start+packed.size();
            const auto address=static_cast<std::uint32_t>((end/32768U)<<16) | (0x8000U+(end&32767U));
            const auto decoded=decrunch_reverse(RomImage{std::move(bytes)},address);
            require(decoded.bytes==input,"Reverse stream did not round trip");
        }
        for (const auto size : {0U,65521U,65536U}) {
            bool rejected{};
            try { (void)crunch_reverse_literals(std::vector<std::uint8_t>(size)); }
            catch (const std::invalid_argument&) { rejected=true; }
            require(rejected,"Invalid reverse stream length accepted");
        }
        if (argc==3) {
            const auto rom=RomImage::load(argv[1]);
            const auto symbols=SymbolMap::load(argv[2]);
            const auto address=[&](const char* name) { return symbols.find(name).at(0); };
            auto image=rom.bytes();
            constexpr unsigned start=63*32768;
            for (const auto size : {1U,31U,256U,513U,8192U,16384U}) {
                std::vector<std::uint8_t> input(size);
                for (unsigned i=0;i<size;++i) input[i]=static_cast<std::uint8_t>(i*37U ^ (i>>8));
                const auto packed=crunch_reverse_literals(input);
                require(packed.size()<32768 && std::all_of(rom.bytes().begin()+start,rom.bytes().begin()+start+packed.size(),
                    [](auto value) { return value==255; }),"GSU fixture would overwrite source bytes");
                std::copy(packed.begin(),packed.end(),image.begin()+start);
                std::array<std::uint8_t,65536> memory{};
                const auto put=[&](const char* name,std::uint16_t value) {
                    const auto at=address(name)&65535U;
                    memory[at]=static_cast<std::uint8_t>(value);memory[(at+1)&65535U]=static_cast<std::uint8_t>(value>>8);
                };
                put("M_ENDDATA",static_cast<std::uint16_t>(0x8000+packed.size()));
                put("M_ENDDATABNK",63);put("M_DECADDR",0x4000);put("M_DECOFFSET",0);
                starfox::simulation::SuperFx gsu{image,memory};
                gsu.write_io(0x3a,0x19);
                const auto entry=address("MDECRUNCH");
                gsu.write_io(0x34,static_cast<std::uint8_t>(entry>>16));
                gsu.write_io(0x1e,static_cast<std::uint8_t>(entry));
                gsu.write_io(0x1f,static_cast<std::uint8_t>(entry>>8));
                (void)gsu.run();
                require(!(gsu.read_io(0x30)&32),"Source GSU decompressor did not stop");
                require(std::equal(input.begin(),input.end(),memory.begin()+0x4000),"Source GSU decoder disagrees with localized artwork stream");
            }
            std::cout << "Source GSU MDECRUNCH accepted all six literal-stream fixtures\n";
        }
        std::cout << "Reverse-crunch length, alignment, roundtrip and input checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
