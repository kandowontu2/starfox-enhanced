#include "starfox/assets/starfox2_localization.hpp"
#include "starfox/assets/starfox2_artwork.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/localization/starfox2_native.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

namespace starfox::assets {
std::vector<std::uint8_t> localize_starfox2_rom(
        std::span<const std::uint8_t> source,const SymbolMap& symbols,std::uint8_t language) {
    namespace data = localization::sf2;
    if (language > 5) throw std::invalid_argument("Unsupported Star Fox 2 language");
    if (language == 0 || language == 5) return {source.begin(),source.end()};
    if (source.size() != 2097152 || crc32(source) != data::source_rom_crc)
        throw std::runtime_error("Star Fox 2 localization requires the matching source cartridge");
    const auto symbol = [&](std::string_view name) {
        const auto& entries = symbols.find(std::string{name});
        if (entries.size() != 1) throw std::runtime_error(std::string("Missing Star Fox 2 text symbol: ")+std::string{name});
        return entries.front();
    };
    const auto offset = [&](std::uint32_t address) -> std::size_t {
        if ((address & 0xffffU) < 0x8000U || (address >> 16) >= 0x40U)
            throw std::runtime_error("Star Fox 2 text address is not mapped LoROM");
        const auto result = (address >> 16)*32768U+(address & 0x7fffU);
        if (result >= source.size()) throw std::runtime_error("Star Fox 2 text address is outside cartridge");
        return result;
    };
    const std::array<std::string_view,data::message_count>* records{};
    std::span<const std::uint8_t> font;
    std::span<const std::uint8_t> title_font;
    switch (language) {
    case 1: records=&data::messages_ja; font={data::font_ja,sizeof(data::font_ja)-1}; break;
    case 2: records=&data::messages_de; font={data::font_de,sizeof(data::font_de)-1}; title_font={data::title_font_de,sizeof(data::title_font_de)-1}; break;
    case 3: records=&data::messages_fr; font={data::font_fr,sizeof(data::font_fr)-1}; title_font={data::title_font_fr,sizeof(data::title_font_fr)-1}; break;
    case 4: records=&data::messages_es; font={data::font_es,sizeof(data::font_es)-1}; title_font={data::title_font_es,sizeof(data::title_font_es)-1}; break;
    default: throw std::logic_error("Missing Star Fox 2 language catalog");
    }
    const auto table_address = symbol("MESSAGETABLE");
    const auto table = offset(table_address), bank_begin = table & ~std::size_t(32767);
    const auto bank_end = bank_begin+32768;
    if (table+data::message_count*2 > bank_end)
        throw std::runtime_error("Star Fox 2 message table crosses its cartridge bank");
    auto padding = bank_end;
    while (padding > bank_begin && source[padding-1] == 0xffU) --padding;
    padding = (padding+15U) & ~std::size_t(15);
    std::size_t required{};
    for (const auto text : *records) required += 3+text.size();
    if (padding < table+data::message_count*2 || required > bank_end-padding)
        throw std::runtime_error("Star Fox 2 translated messages exceed the reserved bank space");
    const auto font_offset = offset(symbol("NORMALFONT"));
    const auto title_offset = title_font.empty()?0U:((font.size()+15U)&~std::size_t(15));
    if (font.size() > data::original_font_size || title_offset+title_font.size()>data::original_font_size
        || data::original_font_size > source.size()-font_offset
        || crc32(source.subspan(font_offset,data::original_font_size)) != data::original_font_crc)
        throw std::runtime_error("Star Fox 2 native font does not match the imported source");
    std::vector<std::uint8_t> output{source.begin(),source.end()};
    auto cursor = padding;
    for (std::size_t index=0;index<data::message_count;++index) {
        const auto pointer = source[table+index*2] | (std::uint16_t(source[table+index*2+1]) << 8);
        const auto original = offset((table_address & 0xff0000U) | pointer);
        if (original+2 >= bank_end) throw std::runtime_error("Star Fox 2 message metadata crosses its cartridge bank");
        const auto next = static_cast<std::uint16_t>(0x8000U+cursor-bank_begin);
        output[table+index*2] = static_cast<std::uint8_t>(next);
        output[table+index*2+1] = static_cast<std::uint8_t>(next >> 8);
        // Keep each source speaker/voice-class pair exactly, including blank
        // and control-only records. Only the text and its terminator move.
        output[cursor++] = source[original];
        output[cursor++] = source[original+1];
        const auto text = (*records)[index];
        for (const auto byte : text) output[cursor++] = static_cast<std::uint8_t>(byte);
        output[cursor++] = 0;
    }
    std::fill_n(output.begin()+font_offset,data::original_font_size,0U);
    std::copy(font.begin(),font.end(),output.begin()+font_offset);
    if(!title_font.empty())std::copy(title_font.begin(),title_font.end(),output.begin()+font_offset+title_offset);
    // Title/difficulty rows share the message table but SCORE_MESSAGEINIT
    // selected ATOZFONT, an English-only alphabet without accented/Japanese
    // glyphs. Retarget its one verified LDA immediate to the native localized
    // font; no executable instruction or game-flow branch changes.
    const auto title_font_load = offset(symbol("SCORE_MESSAGEINIT"));
    const auto old_title_font = static_cast<std::uint16_t>(symbol("ATOZFONT"));
    if (source[title_font_load] != 0xa9U || source[title_font_load+1] != (old_title_font&255U)
        || source[title_font_load+2] != (old_title_font>>8))
        throw std::runtime_error("Star Fox 2 title font load differs from the verified source");
    const auto localized_title_font = static_cast<std::uint16_t>(symbol("NORMALFONT")+title_offset);
    output[title_font_load+1] = static_cast<std::uint8_t>(localized_title_font);
    output[title_font_load+2] = static_cast<std::uint8_t>(localized_title_font>>8);
    if (language >= 2) {
        const auto index = language-2;
        for (const auto& record : data::static_text) {
            const auto destination = offset(symbol(record.symbol));
            const auto& value = record.values[index];
            if (record.source.size() > source.size()-destination || value.size() > record.source.size()
                || !std::equal(record.source.begin(),record.source.end(),
                    reinterpret_cast<const char*>(source.data()+destination)))
                throw std::runtime_error("Star Fox 2 static text differs from its source slot");
            std::fill_n(output.begin()+destination,record.source.size(),0U);
            std::copy(value.begin(),value.end(),output.begin()+destination);
        }
        // Credit rows have source-relative pointers. Relocate whole records
        // rather than truncating translated production roles to English byte
        // counts. Palette/font flags, blank rows and all staff names survive.
        const auto credits = offset(symbol("TECHNICAL_DATA"));
        const auto text_base = offset(symbol("TECHNICAL_DATA_TEXT"));
        const auto credits_bank = credits & ~std::size_t(32767);
        if ((text_base & ~std::size_t(32767)) != credits_bank)
            throw std::runtime_error("Star Fox 2 credits use an unsupported text bank");
        struct Credit { std::uint8_t flags; std::string_view text; };
        std::vector<Credit> rows;
        auto table_cursor = credits;
        std::size_t text_bytes{};
        for (;rows.size()<256;table_cursor+=2) {
            if (table_cursor+2 > credits_bank+32768)
                throw std::runtime_error("Star Fox 2 credits table crosses its bank");
            const unsigned relative = source[table_cursor] | (unsigned(source[table_cursor+1]) << 8);
            if (relative == 65535U) break;
            const auto begin = text_base+relative;
            if (begin >= credits_bank+32768)
                throw std::runtime_error("Star Fox 2 credits text crosses its bank");
            auto end = begin+1;
            while (end < credits_bank+32768 && source[end] != 0) ++end;
            if (end == credits_bank+32768)
                throw std::runtime_error("Unterminated Star Fox 2 credits row");
            std::string_view text{reinterpret_cast<const char*>(source.data()+begin+1),end-begin-1};
            for (const auto& translated : data::credit_text)
                if (text == translated.source) { text = translated.values[index]; break; }
            rows.push_back({source[begin],text});
            text_bytes += text.size()+2;
        }
        if (rows.empty() || rows.size()==256)
            throw std::runtime_error("Invalid Star Fox 2 credits table");
        const auto available_end = credits_bank+32768-(credits_bank==0 ? 64U : 0U);
        std::size_t storage{};
        for (auto candidate = (table_cursor+2+15U)&~std::size_t(15);
             candidate+text_bytes <= available_end;candidate+=16) {
            if (std::all_of(source.begin()+candidate,source.begin()+candidate+text_bytes,
                [](auto value) { return value==0xffU; })) { storage=candidate; break; }
        }
        if (!storage || storage < text_base || storage+text_bytes-text_base > 65535U)
            throw std::runtime_error("Star Fox 2 translated credits exceed reserved bank space");
        cursor = storage;
        for (std::size_t row=0;row<rows.size();++row) {
            const auto relative = static_cast<std::uint16_t>(cursor-text_base);
            output[credits+row*2] = static_cast<std::uint8_t>(relative);
            output[credits+row*2+1] = static_cast<std::uint8_t>(relative >> 8);
            output[cursor++] = rows[row].flags;
            for (const auto byte : rows[row].text) output[cursor++] = static_cast<std::uint8_t>(byte);
            output[cursor++] = 0;
        }
    }
    localize_starfox2_artwork(source,output,symbols,language);
    return output;
}
} // namespace starfox::assets
