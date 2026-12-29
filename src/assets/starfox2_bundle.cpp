#include "starfox/assets/starfox2_bundle.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/assets/runtime_bundle.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>

namespace starfox::assets {
namespace {
constexpr std::string_view magic = "SF2AS002";
constexpr std::string_view legacy_magic = "SF2AS001";
constexpr std::size_t retail_size = 1U << 20U;
constexpr std::size_t source_size = 2U << 20U;
constexpr std::size_t header_size = 36;
constexpr std::size_t trailer_size = 4;
constexpr std::size_t maximum_size = 4U << 20U;
struct Variant { std::uint32_t id, checksum; const char* name; };
constexpr std::array variants{
    Variant{0,0x87653732U,"Star Fox 2 (USA, Europe)"},
    Variant{1,0x3753682fU,"Star Fox 2 (Japan, Classic Mini / Switch Online)"},
};

void append(std::vector<std::uint8_t>& bytes,std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}
std::uint32_t word(std::span<const std::uint8_t> bytes,std::size_t offset) {
    if (offset > bytes.size() || bytes.size()-offset < 4)
        throw std::runtime_error("Starfox2-Assets.BIN has a truncated header");
    return std::uint32_t(bytes[offset]) | (std::uint32_t(bytes[offset+1]) << 8)
        | (std::uint32_t(bytes[offset+2]) << 16) | (std::uint32_t(bytes[offset+3]) << 24);
}
bool begins(std::span<const std::uint8_t> bytes,std::string_view prefix) {
    return bytes.size() >= prefix.size() && std::equal(prefix.begin(),prefix.end(),bytes.begin());
}
const Variant& identify(std::span<const std::uint8_t> rom) {
    if (rom.size() == retail_size) {
        const auto checksum = crc32(rom);
        for (const auto& variant : variants) if (variant.checksum == checksum) return variant;
    }
    throw std::runtime_error("Select an unmodified retail Star Fox 2 USA/Europe or Japanese Classic Mini ROM (.sfc/.smc). Prototypes, hacks, Star Fox 1 and ZIP archives are not supported.");
}
std::string normalize(std::span<const std::uint8_t> bytes) {
    std::string result;
    result.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (bytes[i] == '\r') {
            if (i+1 < bytes.size() && bytes[i+1] == '\n') ++i;
            result.push_back('\n');
        } else result.push_back(static_cast<char>(bytes[i]));
    }
    return result;
}
std::span<const std::uint8_t> bytes(const std::string& text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()),text.size()};
}
struct Resources {
    std::span<const std::uint8_t> patch,japan;
    std::string symbols;
    std::uint32_t manifest;
};
Resources resources(Starfox2ResourceProvider provider) {
    if (!provider) throw std::invalid_argument("Missing Star Fox 2 resource provider");
    const auto patch = provider(130), symbols = provider(131), japan = provider(132);
    if (patch.size() < 16 || japan.size() < 16 || symbols.empty())
        throw std::runtime_error("The game is missing its Star Fox 2 source patches or symbols");
    const std::array manifest_resources{RuntimeManifestResource{patch},
        RuntimeManifestResource{symbols,true},RuntimeManifestResource{japan}};
    return {patch,japan,normalize(symbols),runtime_asset_manifest(manifest_resources)};
}
std::span<const std::uint8_t> legacy_rom(std::span<const std::uint8_t> input) {
    if (input.size() != 24+retail_size+trailer_size || word(input,8) != 1
        || word(input,16) != retail_size
        || crc32(input.first(input.size()-trailer_size)) != word(input,input.size()-trailer_size))
        throw std::runtime_error("The old Starfox2-Assets.BIN is corrupt; select the retail ROM again");
    const auto rom = input.subspan(24,retail_size);
    const auto& variant = identify(rom);
    if (word(input,12) != variant.id || word(input,20) != variant.checksum)
        throw std::runtime_error("The old Starfox2-Assets.BIN has inconsistent cartridge metadata");
    return rom;
}
}

Starfox2BundlePayload decode_starfox2_bundle(std::span<const std::uint8_t> input,
        Starfox2ResourceProvider provider) {
    if (!begins(input,magic) || input.size() < header_size+trailer_size || input.size() > maximum_size)
        throw std::runtime_error("Starfox2-Assets.BIN is not a supported source-built Star Fox 2 asset file");
    const auto embedded = resources(provider);
    if (word(input,8) != 2 || word(input,12) != embedded.manifest)
        throw std::runtime_error("Starfox2-Assets.BIN was built for a different game version; select the retail ROM to rebuild it");
    const auto variant = word(input,16), rom_length = word(input,20), symbol_length = word(input,24);
    if (variant >= variants.size() || rom_length != source_size
        || symbol_length != embedded.symbols.size()
        || input.size() != header_size+source_size+embedded.symbols.size()+trailer_size)
        throw std::runtime_error("Starfox2-Assets.BIN has invalid cartridge metadata or payload sizes");
    if (crc32(input.first(input.size()-trailer_size)) != word(input,input.size()-trailer_size))
        throw std::runtime_error("Starfox2-Assets.BIN failed its file checksum");
    const auto rom = input.subspan(header_size,rom_length), symbols = input.subspan(header_size+rom_length,symbol_length);
    if (crc32(rom) != word(input,28) || word(input,28) != word(embedded.patch,embedded.patch.size()-8)
        || crc32(symbols) != word(input,32) || !std::equal(symbols.begin(),symbols.end(),bytes(embedded.symbols).begin()))
        throw std::runtime_error("Starfox2-Assets.BIN contains corrupt or incompatible source assets");
    return {{rom.begin(),rom.end()},embedded.symbols};
}

Starfox2Import prepare_starfox2_input(std::span<const std::uint8_t> input,
        Starfox2ResourceProvider provider) {
    if (begins(input,magic)) {
        (void)decode_starfox2_bundle(input,provider);
        return {{input.begin(),input.end()},variants[word(input,16)].name};
    }
    if (begins(input,legacy_magic)) input = legacy_rom(input);
    if (input.size() == retail_size+512) input = input.subspan(512);
    const auto& variant = identify(input);
    const auto embedded = resources(provider);
    const auto retail = variant.id ? apply_bps_patch(input,embedded.japan)
                                  : std::vector<std::uint8_t>{input.begin(),input.end()};
    if (retail.size() != retail_size || crc32(retail) != variants[0].checksum)
        throw std::runtime_error("Star Fox 2 regional cartridge conversion failed");
    const auto rom = apply_bps_patch(retail,embedded.patch);
    if (rom.size() != source_size)
        throw std::runtime_error("Star Fox 2 source patch produced an invalid cartridge size");
    std::vector<std::uint8_t> output;
    output.reserve(header_size+rom.size()+embedded.symbols.size()+trailer_size);
    output.insert(output.end(),magic.begin(),magic.end());
    append(output,2); append(output,embedded.manifest); append(output,variant.id);
    append(output,static_cast<std::uint32_t>(rom.size()));
    append(output,static_cast<std::uint32_t>(embedded.symbols.size()));
    append(output,crc32(rom)); append(output,crc32(bytes(embedded.symbols)));
    output.insert(output.end(),rom.begin(),rom.end());
    output.insert(output.end(),embedded.symbols.begin(),embedded.symbols.end());
    append(output,crc32(output));
    (void)decode_starfox2_bundle(output,provider);
    return {std::move(output),variant.name};
}
} // namespace starfox::assets
