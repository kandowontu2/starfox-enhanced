#include "starfox/assets/starfox2_artwork.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/assets/decrunch.hpp"
#include "starfox/assets/reverse_crunch.hpp"
#include "starfox/localization/starfox2_artwork.hpp"
#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <string>

namespace starfox::assets {
void localize_starfox2_artwork(std::span<const std::uint8_t> source,
        std::vector<std::uint8_t>& output,const SymbolMap& symbols,std::uint8_t language) {
    namespace data=localization::sf2;
    if (language>5) throw std::invalid_argument("Unsupported Star Fox 2 artwork language");
    if (language==0 || language==5) return;
    if (source.size()!=2097152 || output.size()!=source.size() || crc32(source)!=data::artwork_source_rom_crc)
        throw std::runtime_error("Star Fox 2 artwork does not match the source build");
    constexpr std::array locales{"en","ja","de","fr","es","en-GB"};
    const auto patches=data::artwork_patches(locales[language]);
    if (patches.empty()) throw std::runtime_error("Missing native Star Fox 2 artwork locale");
    const auto symbol=[&](std::string_view name) {
        const auto& values=symbols.find(std::string{name});
        if (values.size()!=1) throw std::runtime_error("Missing native artwork symbol: "+std::string{name});
        return values.front();
    };
    const RomImage image{{source.begin(),source.end()}};
    const auto bank_variable=symbol("M_ENDDATABNK"),pointer_variable=symbol("M_ENDDATA");
    int storage_bank=-1;
    std::size_t used{};
    const auto reserve=[&](std::size_t size) -> std::size_t {
        if (size>=32768) throw std::runtime_error("Localized Star Fox 2 archive exceeds one bank");
        if (storage_bank<0 || size+used>=32768) {
            int selected=-1;
            for (int candidate=storage_bank<0?63:storage_bank-1;candidate>=0;--candidate) {
                const auto first=std::size_t(candidate)*32768;
                if (std::all_of(source.begin()+first,source.begin()+first+32768,[](auto byte) { return byte==255; })
                    && std::all_of(output.begin()+first,output.begin()+first+32768,[](auto byte) { return byte==255; })) {
                    selected=candidate;break;
                }
            }
            if (selected<0) throw std::runtime_error("No empty cartridge bank for Star Fox 2 translated artwork");
            storage_bank=selected;used=0;
        }
        if (storage_bank<0) throw std::runtime_error("No free cartridge bank for Star Fox 2 artwork");
        const auto result=std::size_t(storage_bank)*32768+used;
        used+=size;
        return result;
    };
    std::set<std::uint32_t> seen;
    for (const auto& patch : patches) {
        if (!seen.insert(patch.end_address).second || symbol(patch.source_label)!=patch.end_address)
            throw std::runtime_error("Inconsistent Star Fox 2 artwork patch label");
        auto decoded=decrunch_reverse(image,patch.end_address).bytes;
        if (decoded.size()!=patch.decoded_size || patch.output_size!=patch.decoded_size
            || crc32(decoded)!=patch.original_crc)
            throw std::runtime_error("Star Fox 2 source artwork differs from its audited atlas");
        std::size_t previous_end{};
        for (const auto& delta : patch.deltas) {
            if (delta.bytes.empty() || delta.offset<previous_end || delta.offset>decoded.size()
                || delta.bytes.size()>decoded.size()-delta.offset)
                throw std::runtime_error("Invalid Star Fox 2 artwork byte delta");
            std::copy(delta.bytes.begin(),delta.bytes.end(),decoded.begin()+delta.offset);
            previous_end=delta.offset+delta.bytes.size();
        }
        const auto archive=crunch_reverse_literals(decoded);
        const auto begin=reserve(archive.size()),end=begin+archive.size();
        const auto new_end=static_cast<std::uint32_t>(((end/32768)<<16) | (0x8000+(end&32767)));
        std::copy(archive.begin(),archive.end(),output.begin()+begin);
        // BGMACS.INC/decvramnotrans and decram emit exactly this pair of
        // 16-bit immediate loads and long stores. Restrict matches to native
        // code banks and change only their four address bytes; instructions,
        // destination/length parameters and branches stay byte-identical.
        const auto old_end=patch.end_address;
        const std::array<std::uint8_t,14> pattern{0xa9,std::uint8_t(old_end>>16),0,0x8f,
            std::uint8_t(bank_variable),std::uint8_t(bank_variable>>8),std::uint8_t(bank_variable>>16),
            0xa9,std::uint8_t(old_end),std::uint8_t(old_end>>8),0x8f,
            std::uint8_t(pointer_variable),std::uint8_t(pointer_variable>>8),std::uint8_t(pointer_variable>>16)};
        unsigned references{};
        for (std::size_t at=0;at+pattern.size()<=18*32768;++at) {
            if (!std::equal(pattern.begin(),pattern.end(),source.begin()+at)) continue;
            output[at+1]=static_cast<std::uint8_t>(new_end>>16);
            output[at+2]=static_cast<std::uint8_t>(new_end>>24);
            output[at+8]=static_cast<std::uint8_t>(new_end);
            output[at+9]=static_cast<std::uint8_t>(new_end>>8);
            ++references;
        }
        const auto destination_variable=symbol("M_DECADDR"),offset_variable=symbol("M_DECOFFSET");
        const auto decode_base=symbol("DEC_BASE");
        const std::array<std::uint8_t,29> delayed_bank_pattern{
            0xa9,std::uint8_t(old_end),std::uint8_t(old_end>>8),0x8f,
            std::uint8_t(pointer_variable),std::uint8_t(pointer_variable>>8),std::uint8_t(pointer_variable>>16),
            0xa9,std::uint8_t(decode_base),std::uint8_t(decode_base>>8),0x8f,
            std::uint8_t(destination_variable),std::uint8_t(destination_variable>>8),std::uint8_t(destination_variable>>16),
            0xa9,0,0,0x8f,std::uint8_t(offset_variable),std::uint8_t(offset_variable>>8),std::uint8_t(offset_variable>>16),
            0xe2,0x20,0xa9,std::uint8_t(old_end>>16),0x8f,
            std::uint8_t(bank_variable),std::uint8_t(bank_variable>>8),std::uint8_t(bank_variable>>16)};
        // KMACS.INC/km_decrunchcgx writes the pointer first and the bank in
        // 8-bit mode after setting the destination and offset. Guard its full
        // sequence, never an isolated immediate value.
        for (std::size_t at=0;at+delayed_bank_pattern.size()<=18*32768;++at) {
            if (!std::equal(delayed_bank_pattern.begin(),delayed_bank_pattern.end(),source.begin()+at)) continue;
            output[at+1]=static_cast<std::uint8_t>(new_end);
            output[at+2]=static_cast<std::uint8_t>(new_end>>8);
            output[at+24]=static_cast<std::uint8_t>(new_end>>16);
            ++references;
        }
        if (!references)
            throw std::runtime_error("No verified decrunch reference for Star Fox 2 artwork: "+std::string{patch.source_label});
    }
    for (const auto& patch : data::artwork_rom_patches(locales[language])) {
        const auto at=image.lorom_offset(patch.address);
        if (patch.bytes.size()!=patch.expected.size() || patch.bytes.empty()
            || patch.bytes.size()>source.size()-at
            || !std::equal(patch.expected.begin(),patch.expected.end(),reinterpret_cast<const char*>(source.data()+at)))
            throw std::runtime_error("Star Fox 2 native artwork table differs from audited source");
        std::copy(patch.bytes.begin(),patch.bytes.end(),output.begin()+at);
    }
}
} // namespace starfox::assets
