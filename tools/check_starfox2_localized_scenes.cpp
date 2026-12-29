#include "starfox/assets/rom.hpp"
#include "starfox/assets/starfox2_localization.hpp"
#include "starfox/input/buttons.hpp"
#include "starfox/simulation/starfox2_session.hpp"
#include "starfox/simulation/superfx.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/palette.hpp"
#include "starfox/localization/bitmap_font.hpp"
#include "../third_party/lodepng/lodepng.h"
#include <array>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <stdexcept>

// Captures actual source-flow menus/briefings with ordinary controller input.
// No window or playback; one final contact sheet, never a frame dump sequence.
int main(int argc,char** argv) {
    try {
        if (argc != 4 && (argc!=5 || std::string_view(argv[4])!="--english-only"))
            throw std::runtime_error("usage: check_starfox2_localized_scenes SOURCE_ROM SYMBOLS OUTPUT_PNG [--english-only]");
        const auto source=starfox::assets::RomImage::load(argv[1]);
        const auto symbols=starfox::assets::SymbolMap::load(argv[2]);
        constexpr unsigned scene_width=256,scene_height=224,label_height=12;
        constexpr unsigned width=scene_width*4,height=(scene_height+label_height)*5;
        std::vector<std::uint8_t> sheet(width*height*4,0);
        for (std::size_t pixel=3;pixel<sheet.size();pixel+=4) sheet[pixel]=255;
        const auto label=[&](const char* text,unsigned left,unsigned top) {
            for (;*text;++text,left+=6) {
                const auto* glyph=starfox::localization::glyph(static_cast<unsigned char>(*text));
                if (!glyph) continue;
                for (unsigned y=0;y<8;++y) for (unsigned x=0;x<8;++x)
                    if (glyph->rows[y]&(128U>>x)) {
                        const auto at=((top+y)*width+left+x)*4;
                        sheet[at]=sheet[at+1]=sheet[at+2]=255;
                    }
            }
        };
        constexpr std::array names{"ENGLISH","JAPANESE","GERMAN","FRENCH","SPANISH"};
        for (std::uint8_t language=0;language<(argc==5?1:5);++language) {
            starfox::simulation::Starfox2Session game{starfox::assets::RomImage{source.bytes()},symbols,{},language};
            std::array<bool,3> captured{};
            std::uint64_t elapsed{},next_press{},release_at{},stable_at{};
            unsigned previous_menu=~0U,previous_mode=~0U;
            bool pressed{};
            const auto capture=[&](unsigned scene) {
                std::vector<std::uint8_t> rgba;
                starfox::render::Starfox2Compositor compositor;
                compositor.draw(game.ppu_state(),rgba);
                if(language==0 && scene==2) {
                    auto path=std::filesystem::path(argv[3]).parent_path()/"starfox2-map-native.png";
                    const auto error=lodepng::encode(path.string(),rgba,scene_width,scene_height);
                    if(error)throw std::runtime_error(lodepng_error_text(error));
                    const auto dump=[&](const char* extension,auto bytes){
                        auto file_path=path;file_path.replace_extension(extension);
                        std::ofstream file(file_path,std::ios::binary);
                        file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
                    };
                    const auto& ppu=game.ppu_state();
                    dump(".vram",std::span{ppu.vram});dump(".oam",std::span{ppu.oam});
                    dump(".cgram",std::span{reinterpret_cast<const std::uint8_t*>(ppu.cgram.data()),512});
                    for(const auto bank:{0x7e0000U,0x700000U}) {
                        const auto size=bank==0x7e0000U?131072U:65536U;
                        std::vector<std::uint8_t> bytes(size);
                        for(unsigned index=0;index<size;index+=2) {
                            const auto value=game.source_ram_word(bank+index);
                            bytes[index]=std::uint8_t(value);bytes[index+1]=std::uint8_t(value>>8);
                        }
                        dump(bank==0x7e0000U?".wram":".gsuram",std::span{bytes});
                    }
                    std::cout<<"Native map BG mode="<<unsigned(ppu.background_mode)
                        <<" BG1="<<ppu.bg1_character_base<<'/'<<ppu.bg1_screen_base
                        <<" BG2="<<ppu.bg2_character_base<<'/'<<ppu.bg2_screen_base
                        <<" BG3="<<ppu.bg3_character_base<<'/'<<ppu.bg3_screen_base
                        <<" message="<<game.source_word("M_MAPMESSAGENO")
                        <<" counter="<<game.source_word("M_MAPMESSAGE_COUNTER")<<'\n';
                    for(unsigned row:{0U,16U,160U,176U,192U,208U}) {
                        const auto& raster=ppu.source_raster[row];
                        std::cout<<"raster "<<row<<" main/sub="<<unsigned(raster.main)<<'/'<<unsigned(raster.sub)
                            <<" display="<<unsigned(raster.display)<<" scroll="<<ppu.source_scroll[0][row]
                            <<','<<ppu.source_scroll[1][row]<<'/'<<ppu.source_scroll[2][row]<<','<<ppu.source_scroll[3][row]<<'\n';
                    }
                }
                const auto top=language*(scene_height+label_height),left=scene*scene_width;
                for (unsigned y=0;y<scene_height;++y)
                    std::copy_n(rgba.begin()+y*scene_width*4,scene_width*4,
                        sheet.begin()+((top+label_height+y)*width+left)*4);
                label(names[language],left,top+2);
                label(scene==0?"MENU":scene==1?"DIFFICULTY":"BRIEFING",left+80,top+2);
                captured[scene]=true;
            };
            for (unsigned slice=0;slice<30000 && !captured[2];++slice) {
                const unsigned mode=game.source_word("KW_GAMEMODE");
                const unsigned menu=game.source_word("TIW_SPRMODE")&255U;
                const bool title=mode==0 && (game.source_word("KW_DEMONUMBER")&255U)==4;
                if (menu!=previous_menu || mode!=previous_mode) {
                    previous_menu=menu;previous_mode=mode;
                    pressed=false;next_press=elapsed+2'200'000'000ULL;stable_at=elapsed+1'800'000'000ULL;
                }
                if (title && elapsed>=stable_at) {
                    if (menu==1 && !captured[0]) capture(0);
                    if (menu==2 && !captured[1]) capture(1);
                }
                const auto message=game.source_word("M_MAPMESSAGENO");
                const auto message_counter=game.source_word("M_MAPMESSAGE_COUNTER");
                if ((mode==4 || mode==7) && message>0 && message<216
                    && message_counter>=24 && elapsed>=stable_at+500'000'000ULL) {
                    capture(2);
                    break;
                }
                if (pressed && elapsed>=release_at) { pressed=false;next_press=elapsed+500'000'000ULL; }
                if (title && !pressed && elapsed>=next_press
                    && !(game.source_word("KW_KEYENABLETIMER")&255U)) {
                    pressed=true;release_at=elapsed+200'000'000ULL;
                }
                const auto result=game.advance(title && pressed ? starfox::input::start : 0);
                elapsed+=result.duration.count();
            }
            if (!std::all_of(captured.begin(),captured.end(),[](auto value) { return value; }))
                throw std::runtime_error(std::string("Missing native localization scenes: ")+names[language]
                    +" menu="+std::to_string(captured[0])+" difficulty="+std::to_string(captured[1])
                    +" briefing="+std::to_string(captured[2]));
            const auto rom=starfox::assets::localize_starfox2_rom(source.bytes(),symbols,language);
            const starfox::assets::RomImage localized{rom};
            const auto address=[&](const char* name) {return symbols.find(name).at(0);};
            const auto table=address("MESSAGETABLE");
            const auto record=(table&0xff0000U)|localized.read16(table);
            std::array<std::uint8_t,65536> memory{};
            const auto put=[&](const char* name,std::uint16_t value) {
                const auto at=address(name)&65535U;
                memory[at]=static_cast<std::uint8_t>(value);memory[(at+1)&65535U]=static_cast<std::uint8_t>(value>>8);
            };
            put("M_FONT",static_cast<std::uint16_t>(address("NORMALFONT")));
            put("M_TXTDATA",static_cast<std::uint16_t>(record+2));put("M_TXTDATABANK",static_cast<std::uint16_t>(record>>16));
            put("M_X1",4);put("M_Y1",8);put("M_VISUALWIDTH",110);put("M_TEXTCOLOUR",15);
            starfox::simulation::SuperFx gsu{rom,memory};
            gsu.write_io(0x38,0x10);gsu.write_io(0x3a,0x19);
            const auto entry=address("MPRINTWWSTRING");
            gsu.write_io(0x34,static_cast<std::uint8_t>(entry>>16));
            gsu.write_io(0x1e,static_cast<std::uint8_t>(entry));gsu.write_io(0x1f,static_cast<std::uint8_t>(entry>>8));
            (void)gsu.run();
            if(gsu.read_io(0x30)&32)throw std::runtime_error("Native radio text job did not complete");
            const auto top=language*(scene_height+label_height),left=3*scene_width;
            label(names[language],left,top+2);label("GSU RADIO",left+80,top+2);
            for(unsigned y=0;y<112;++y)for(unsigned x=0;x<128;++x) {
                const auto tile=((x&248U)<<1U)+((y&248U)>>3U);
                const auto at=0x4000+tile*32+(y&7U)*2;
                unsigned ink{};
                for(unsigned plane=0;plane<4;++plane)
                    ink|=((memory[at+(plane/2)*16+(plane&1)]>>(7-(x&7)))&1U)<<plane;
                for(unsigned sy=0;sy<2;++sy)for(unsigned sx=0;sx<2;++sx) {
                    const auto pixel=((top+label_height+y*2+sy)*width+left+x*2+sx)*4;
                    sheet[pixel]=sheet[pixel+1]=sheet[pixel+2]=ink?255:0;
                }
            }
            std::cout << names[language] << " actual menu/difficulty/briefing and source GSU radio job captured\n";
        }
        const auto error=lodepng::encode(argv[3],sheet,width,height);
        if (error) throw std::runtime_error(lodepng_error_text(error));
    } catch (const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
