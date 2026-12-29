#include "starfox/assets/starfox2_localization.hpp"
#include "starfox/assets/starfox2_artwork.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/localization/starfox2_native.hpp"
#include "starfox/simulation/superfx.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value,const char* reason) { if (!value) throw std::runtime_error(reason); }
template<class Action> void rejects(Action action) {
    try { action(); } catch (const std::exception&) { return; }
    throw std::runtime_error("Invalid SF2 localization input accepted");
}
}
int main(int argc,char** argv) {
    using namespace starfox::assets;
    try {
        if (argc != 3) throw std::runtime_error("usage: starfox2_localization_tests SOURCE_ROM SYMBOLS");
        const auto source = RomImage::load(argv[1]);
        const auto symbols = SymbolMap::load(argv[2]);
        const auto table_address = symbols.find("MESSAGETABLE").at(0);
        const auto table = source.lorom_offset(table_address);
        const auto font = source.lorom_offset(symbols.find("NORMALFONT").at(0));
        const auto bank = table_address & 0xff0000U;
        for (std::uint8_t language=0;language<6;++language) {
            const auto localized = localize_starfox2_rom(source.bytes(),symbols,language);
            require(localized.size()==source.size(),"Localization changed ROM size");
            if (language==0 || language==5) {
                require(localized==source.bytes(),"English source was altered");
                continue;
            }
            const RomImage translated{localized};
            auto artwork_only=source.bytes();
            localize_starfox2_artwork(source.bytes(),artwork_only,symbols,language);
            const auto address=[&](const char* name) { return symbols.find(name).at(0); };
            std::size_t minimum=source.size(),maximum=0;
            std::array<unsigned,2> maximum_text_height{};
            require(address("MAPMESSAGE_WIDTH")==127 && address("FRIEND_MSG_MAXWIDTH")==112,
                "Source map/radio wrapping widths changed");
            for (unsigned index=0;index<216;++index) {
                const auto original_address=bank | source.read16(table_address+index*2);
                const auto translated_address=bank | translated.read16(table_address+index*2);
                const auto start=translated.lorom_offset(translated_address);
                require(start>table+216*2,"Localized message overlaps source table");
                minimum=std::min(minimum,start);
                require(source.read16(original_address)==translated.read16(translated_address),"Speaker/sound metadata changed");
                auto cursor=start+2;
                unsigned word_width{};
                for (;cursor<localized.size() && localized[cursor];++cursor) {
                    const unsigned character=localized[cursor];
                    if (character==32) { word_width=0;continue; }
                    if (character==17) continue;
                    const unsigned first=localized[font+2],last=localized[font+3];
                    require(character>=first && character<=last,"Localized code has no native font entry");
                    const unsigned glyph=localized[font+7+character-first];
                    if (glyph==255) throw std::runtime_error("Localized code resolves to missing glyph: language="
                        +std::to_string(language)+" record="+std::to_string(index+1)+" code="+std::to_string(character));
                    const auto location=font+7+last-first+1+glyph*2;
                    const unsigned packed=localized[location] | (localized[location+1]<<8);
                    require((packed&2047)+(packed>>11)<=localized[font]*8U,"Localized glyph exceeds font bitmap");
                    word_width+=(packed>>11)+localized[font+4];
                    if (language>=2 && word_width>110) throw std::runtime_error("Localized word exceeds radio width: language="
                        +std::to_string(language)+" record="+std::to_string(index+1));
                }
                require(cursor<((table&~std::size_t(32767))+32768),"Localized text crosses bank");
                maximum=std::max(maximum,cursor+1);
                // Execute the original source's complete wrapped-text GSU
                // routine. Checking lookup tables alone cannot catch a font
                // format that looks valid but renders blank on the real path.
                // Records are reused across consumers. Exercise every record
                // at both source widths instead of inferring its path from ID.
                for (unsigned width_index=0;width_index<2;++width_index) {
                    std::array<std::uint8_t,65536> memory{};
                    const auto put=[&](const char* name,std::uint16_t value) {
                        const auto at=address(name)&65535U;
                        memory[at]=static_cast<std::uint8_t>(value);
                        memory[(at+1)&65535U]=static_cast<std::uint8_t>(value>>8);
                    };
                    put("M_FONT",static_cast<std::uint16_t>(address("NORMALFONT")));
                    put("M_TXTDATA",static_cast<std::uint16_t>(translated_address+2));
                    put("M_TXTDATABANK",static_cast<std::uint16_t>(bank>>16));
                    const unsigned visual_width=width_index==0?127:112;
                    put("M_VISUALWIDTH",visual_width); put("M_TEXTCOLOUR",15);
                    starfox::simulation::SuperFx gsu{localized,memory};
                    gsu.write_io(0x38,0x10); // bitmap at $70:4000, away from variables
                    gsu.write_io(0x3a,0x19); // 16 colours, 192 lines, ROM/RAM available
                    const auto entry=address("MPRINTWWSTRING");
                    gsu.write_io(0x34,static_cast<std::uint8_t>(entry>>16));
                    gsu.write_io(0x1e,static_cast<std::uint8_t>(entry));
                    gsu.write_io(0x1f,static_cast<std::uint8_t>(entry>>8));
                    (void)gsu.run();
                    require(!(gsu.read_io(0x30)&32),"Localized source text routine failed to stop");
                    const auto row_at=address("M_Y1")&65535U;
                    // The source wrapping routine leaves Y at the start of the
                    // next row, including its final one-pixel line gap.
                    const auto next_row=memory[row_at]|(unsigned(memory[(row_at+1)&65535U])<<8);
                    const auto text_height=next_row?next_row-1:0;
                    maximum_text_height[width_index]=std::max(maximum_text_height[width_index],text_height);
                    // The map box is fixed at39px. Radio boxes derive their
                    // height from mStringHeight; compact added Latin also fits39px.
                    if((language>=2 || width_index==0) && text_height>39)
                        throw std::runtime_error("Localized message exceeds native39px box: language="
                            +std::to_string(language)+" record="+std::to_string(index+1)
                            +" width="+std::to_string(visual_width)+" height="+std::to_string(text_height));
                    const bool ink=std::any_of(memory.begin()+0x4000,memory.end(),[](auto value) { return value!=0; });
                    require(ink==(cursor>start+2),"Localized source message drew blank or changed empty control record");
                }
            }
            require(translated.read8(bank | translated.read16(table_address+83*2)+2)==0,"Intentional empty record changed");
            std::vector<std::pair<std::size_t,std::size_t>> extra_ranges;
            const auto title_font_load=source.lorom_offset(address("SCORE_MESSAGEINIT"));
            require(source.bytes()[title_font_load]==0xa9 && localized[title_font_load]==0xa9,
                "Title font load opcode changed");
            const auto dialogue_size=language==1?sizeof(starfox::localization::sf2::font_ja)-1
                :language==2?sizeof(starfox::localization::sf2::font_de)-1
                :language==3?sizeof(starfox::localization::sf2::font_fr)-1:sizeof(starfox::localization::sf2::font_es)-1;
            const auto title_offset=language==1?0U:((dialogue_size+15U)&~std::size_t(15));
            require(source.read16(address("SCORE_MESSAGEINIT")+1)==(address("ATOZFONT")&65535)
                && translated.read16(address("SCORE_MESSAGEINIT")+1)==((address("NORMALFONT")+title_offset)&65535),
                "Title font load does not select the localized glyphs");
            extra_ranges.emplace_back(title_font_load+1,title_font_load+3);
            if (language>=2) {
                for (const auto& text : starfox::localization::sf2::static_text) {
                    const auto at=source.lorom_offset(symbols.find(std::string{text.symbol}).at(0));
                    extra_ranges.emplace_back(at,at+text.source.size());
                    require(std::equal(text.values[language-2].begin(),text.values[language-2].end(),
                        reinterpret_cast<const char*>(localized.data()+at)),"Static label replacement changed");
                }
                const auto credits_address=symbols.find("TECHNICAL_DATA").at(0);
                const auto text_address=symbols.find("TECHNICAL_DATA_TEXT").at(0);
                unsigned count=0;
                std::size_t first=source.size(),last=0;
                for (;count<256 && source.read16(credits_address+count*2)!=65535;++count) {
                    const auto original=text_address+source.read16(credits_address+count*2);
                    const auto relocated=text_address+translated.read16(credits_address+count*2);
                    require(source.read8(original)==translated.read8(relocated),"Credit row flags changed");
                    const auto old_at=source.lorom_offset(original),at=source.lorom_offset(relocated);
                    auto old_end=old_at+1,end=at+1;
                    while (source.bytes()[old_end]) ++old_end;
                    while (localized[end]) ++end;
                    std::string_view expected{reinterpret_cast<const char*>(source.bytes().data()+old_at+1),old_end-old_at-1};
                    for (const auto& entry : starfox::localization::sf2::credit_text)
                        if (expected==entry.source) { expected=entry.values[language-2]; break; }
                    const std::string_view actual{reinterpret_cast<const char*>(localized.data()+at+1),end-at-1};
                    require(actual==expected,"Credit translation or staff name changed");
                    const auto flags=source.read8(original);
                    const auto credit_font=source.lorom_offset(address((flags&64)?"DISPLAYFONT":(flags&32)?"ATOZFONT":"SMALLFONT"));
                    const unsigned glyph_first=source.bytes()[credit_font+2],glyph_last=source.bytes()[credit_font+3];
                    unsigned row_width{};
                    for (const unsigned char character : actual) {
                        if (character==32) {row_width+=source.bytes()[credit_font+1]/2;continue;}
                        if (character<glyph_first || character>glyph_last)
                            throw std::runtime_error("Credit character has no source font entry: "+std::string{actual}+" code="+std::to_string(character));
                        const auto glyph=source.bytes()[credit_font+7+character-glyph_first];
                        require(glyph!=255,"Credit character has no source glyph");
                        const auto width_at=credit_font+7+glyph_last-glyph_first+1+glyph*2;
                        row_width+=((source.bytes()[width_at] | (source.bytes()[width_at+1]<<8))>>11)
                            +source.bytes()[credit_font+4];
                    }
                    if (row_width>224) throw std::runtime_error("Translated credit row exceeds screen width: "
                        +std::string{actual}+" width="+std::to_string(row_width));
                    require((at&~std::size_t(32767))==(old_at&~std::size_t(32767)),"Credit row crossed source bank");
                    first=std::min(first,at);last=std::max(last,end+1);
                }
                require(count>0 && count<256,"Credit table terminator missing");
                require(translated.read16(credits_address+count*2)==65535,"Credit table terminator changed");
                require(std::all_of(source.bytes().begin()+first,source.bytes().begin()+last,
                    [](auto byte) { return byte==255; }),"Credit relocation overwrote source data");
                const auto credits=source.lorom_offset(credits_address);
                extra_ranges.emplace_back(credits,credits+count*2);
                extra_ranges.emplace_back(first,last);
            }
            for (std::size_t offset=0;offset<source.size();++offset) {
                // Artwork has its own archive/operand tests. Composition must
                // reproduce those exact bytes, not broadly permit FF changes.
                if (artwork_only[offset]!=source.bytes()[offset]) {
                    require(localized[offset]==artwork_only[offset],"Text/artwork localization composition differs");
                    continue;
                }
                if ((offset>=table && offset<table+432)
                    || (offset>=font && offset<font+starfox::localization::sf2::original_font_size)
                    || (offset>=minimum && offset<maximum)
                    || std::any_of(extra_ranges.begin(),extra_ranges.end(),[&](auto range) {
                        return offset>=range.first && offset<range.second; })) continue;
                require(localized[offset]==source.bytes()[offset],"Localization modified unrelated source bytes");
            }
            std::cout << "Language " << unsigned(language) << ": all216 records executed source GSU wrapping at map127px/radio112px; max text heights="
                << maximum_text_height[0] << "/" << maximum_text_height[1]
                << "px; native glyphs, guarded title-font pointer, labels/credits, bounds and unchanged gameplay/audio passed\n";
        }
        auto corrupt=source.bytes(); corrupt[0]^=1;
        rejects([&] { (void)localize_starfox2_rom(corrupt,symbols,1); });
        rejects([&] { (void)localize_starfox2_rom(source.bytes(),SymbolMap::parse(""),1); });
        rejects([&] { (void)localize_starfox2_rom(source.bytes(),symbols,6); });
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
