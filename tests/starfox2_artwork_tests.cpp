#include "starfox/assets/starfox2_artwork.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/assets/decrunch.hpp"
#include "starfox/localization/starfox2_artwork.hpp"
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
    namespace data=starfox::localization::sf2;
    try {
        if (argc!=3) throw std::runtime_error("usage: starfox2_artwork_tests SOURCE_ROM SYMBOLS");
        const auto source=RomImage::load(argv[1]);
        const auto symbols=SymbolMap::load(argv[2]);
        const auto symbol=[&](const char* name) { return symbols.find(name).at(0); };
        constexpr std::array locales{"en","ja","de","fr","es","en-GB"};
        for (std::uint8_t language=0;language<6;++language) {
            auto result=source.bytes();
            localize_starfox2_artwork(source.bytes(),result,symbols,language);
            if (language==0 || language==5) {
                require(result==source.bytes(),"English artwork changed");
                continue;
            }
            const RomImage image{result};
            std::vector<std::pair<std::size_t,std::size_t>> allowed;
            const auto patches=data::artwork_patches(locales[language]);
            require(!patches.empty(),"Native artwork locale missing");
            for (const auto& patch : patches) {
                const auto old_end=patch.end_address;
                const auto bank_variable=symbol("M_ENDDATABNK"),pointer_variable=symbol("M_ENDDATA");
                const std::array<std::uint8_t,14> pattern{0xa9,std::uint8_t(old_end>>16),0,0x8f,
                    std::uint8_t(bank_variable),std::uint8_t(bank_variable>>8),std::uint8_t(bank_variable>>16),
                    0xa9,std::uint8_t(old_end),std::uint8_t(old_end>>8),0x8f,
                    std::uint8_t(pointer_variable),std::uint8_t(pointer_variable>>8),std::uint8_t(pointer_variable>>16)};
                std::uint32_t new_end{};
                unsigned references{};
                for (std::size_t at=0;at+pattern.size()<=18*32768;++at) {
                    if (!std::equal(pattern.begin(),pattern.end(),source.bytes().begin()+at)) continue;
                    const auto pointer=(unsigned(result[at+1])<<16) | (unsigned(result[at+2])<<24)
                        | unsigned(result[at+8]) | (unsigned(result[at+9])<<8);
                    if (new_end) require(pointer==new_end,"Resource references disagree");
                    new_end=pointer;
                    allowed.emplace_back(at+1,at+3);allowed.emplace_back(at+8,at+10);
                    ++references;
                }
                const auto destination_variable=symbol("M_DECADDR"),offset_variable=symbol("M_DECOFFSET");
                const auto decode_base=symbol("DEC_BASE");
                for (std::size_t at=0;at+29<=18*32768;++at) {
                    const auto* p=source.bytes().data()+at;
                    if (p[0]!=0xa9 || p[1]!=std::uint8_t(old_end) || p[2]!=std::uint8_t(old_end>>8)
                        || p[3]!=0x8f || p[4]!=std::uint8_t(pointer_variable)
                        || p[5]!=std::uint8_t(pointer_variable>>8) || p[6]!=std::uint8_t(pointer_variable>>16)
                        || p[7]!=0xa9 || p[8]!=std::uint8_t(decode_base) || p[9]!=std::uint8_t(decode_base>>8)
                        || p[10]!=0x8f || p[11]!=std::uint8_t(destination_variable)
                        || p[12]!=std::uint8_t(destination_variable>>8) || p[13]!=std::uint8_t(destination_variable>>16)
                        || p[14]!=0xa9 || p[15] || p[16] || p[17]!=0x8f
                        || p[18]!=std::uint8_t(offset_variable) || p[19]!=std::uint8_t(offset_variable>>8)
                        || p[20]!=std::uint8_t(offset_variable>>16) || p[21]!=0xe2 || p[22]!=0x20
                        || p[23]!=0xa9 || p[24]!=std::uint8_t(old_end>>16) || p[25]!=0x8f
                        || p[26]!=std::uint8_t(bank_variable) || p[27]!=std::uint8_t(bank_variable>>8)
                        || p[28]!=std::uint8_t(bank_variable>>16)) continue;
                    const auto pointer=(unsigned(result[at+24])<<16) | unsigned(result[at+1])
                        | (unsigned(result[at+2])<<8);
                    if (new_end) require(pointer==new_end,"Alternate resource references disagree");
                    new_end=pointer;
                    allowed.emplace_back(at+1,at+3);allowed.emplace_back(at+24,at+25);
                    ++references;
                }
                require(references && new_end && new_end!=old_end,"Native artwork pointer was not retargeted");
                auto expected=decrunch_reverse(source,old_end).bytes;
                require(crc32(expected)==patch.original_crc,"Artwork source CRC mismatch");
                const auto original=expected;
                for (const auto& delta : patch.deltas)
                    std::copy(delta.bytes.begin(),delta.bytes.end(),expected.begin()+delta.offset);
                require(expected!=original,"Artwork locale contains a no-op patch");
                if(patch.source_label=="W0_CCR") {
                    require(expected.size()==6144,"Gameplay atlas footprint changed");
                    for(std::size_t byte=0;byte<expected.size();++byte)if(expected[byte]!=original[byte]) {
                        const auto tile=byte/32;
                        const bool small_hud=(tile>=64 && tile<=66)||(tile>=68 && tile<=71)||(tile>=96 && tile<=103);
                        const bool private_text=(tile>=107 && tile<=109)||(tile>=112 && tile<=123)||tile==125;
                        require(small_hud||private_text,"Gameplay artwork changed numeric or nontext tile geometry");
                    }
                }
                const auto decoded=decrunch_reverse(image,new_end);
                require(decoded.bytes==expected,"Repacked artwork pixels differ from authored translation");
                const auto begin=image.lorom_offset(decoded.compressed_begin),end=image.lorom_offset(new_end);
                require((begin/32768)==(end/32768),"Artwork archive crosses a LoROM bank");
                require(std::all_of(source.bytes().begin()+begin,source.bytes().begin()+end,
                    [](auto byte) { return byte==255; }),"Artwork overwrote occupied source bytes");
                allowed.emplace_back(begin,end);
                std::array<std::uint8_t,65536> memory{};
                const auto put=[&](const char* name,std::uint16_t value) {
                    const auto at=symbol(name)&65535U;
                    memory[at]=static_cast<std::uint8_t>(value);memory[(at+1)&65535U]=static_cast<std::uint8_t>(value>>8);
                };
                put("M_ENDDATA",static_cast<std::uint16_t>(new_end));put("M_ENDDATABNK",static_cast<std::uint16_t>(new_end>>16));
                put("M_DECADDR",0x4000);put("M_DECOFFSET",0);
                starfox::simulation::SuperFx gsu{result,memory};
                gsu.write_io(0x3a,0x19);
                const auto entry=symbol("MDECRUNCH");
                gsu.write_io(0x34,static_cast<std::uint8_t>(entry>>16));
                gsu.write_io(0x1e,static_cast<std::uint8_t>(entry));
                gsu.write_io(0x1f,static_cast<std::uint8_t>(entry>>8));
                (void)gsu.run();
                require(expected.size()<=49152 && std::equal(expected.begin(),expected.end(),memory.begin()+0x4000),
                    "Source GSU could not read translated artwork");
            }
            for (const auto& patch : data::artwork_rom_patches(locales[language])) {
                const auto at=image.lorom_offset(patch.address);
                constexpr std::array audited_oam{"OBJ_READY_R","OBJ_READY_E","OBJ_READY_A","OBJ_READY_D","OBJ_READY_Y",
                    "OBJ_TARGET","OBJ_ENEMYGONE","OBJ_CLEARTIME","OBJ_TOTALTIME"};
                require(std::any_of(audited_oam.begin(),audited_oam.end(),[&](const auto* name) {
                    return symbol(name)==patch.address; }),"Artwork changed an unaudited native table");
                require(patch.bytes.size()==patch.expected.size(),"Native artwork table changed size");
                require(!patch.expected.empty() && patch.bytes.front()==patch.expected.front()
                    && patch.bytes.size()==1U+4U*(static_cast<unsigned char>(patch.expected.front())&63U),
                    "Native artwork object count or size mode changed");
                for(std::size_t sprite=1;sprite<patch.bytes.size();sprite+=4) {
                    const auto character=static_cast<unsigned char>(patch.bytes[sprite+2]);
                    const auto attributes=static_cast<unsigned char>(patch.bytes[sprite+3]);
                    const auto tile=character+((attributes&1U)<<8U)-64U;
                    require((tile>=107 && tile<=109)||(tile>=112 && tile<=123)||tile==125,
                        "Translated object escaped the private text tile pool");
                    require((attributes&62U)==(static_cast<unsigned char>(patch.expected[sprite+3])&62U),
                        "Translated object changed source palette or priority");
                }
                require(std::equal(patch.expected.begin(),patch.expected.end(),reinterpret_cast<const char*>(source.bytes().data()+at)),
                    "Native artwork table source guard changed");
                require(std::equal(patch.bytes.begin(),patch.bytes.end(),reinterpret_cast<const char*>(result.data()+at)),
                    "Native artwork table delta changed");
                allowed.emplace_back(at,at+patch.bytes.size());
            }
            for (std::size_t at=0;at<result.size();++at) {
                if (std::any_of(allowed.begin(),allowed.end(),[&](auto range) { return at>=range.first && at<range.second; })) continue;
                require(result[at]==source.bytes()[at],"Artwork changed unrelated game/audio bytes");
            }
            std::cout << locales[language] << ": " << patches.size() << " native artwork streams, exact pointer guards, GSU decode and unchanged unrelated bytes passed\n";
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
