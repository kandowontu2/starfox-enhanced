#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace starfox::assets {

// A literal-only stream in the existing MDECRUNCH format. Localized UI
// graphics are small; using source-compatible literals avoids a second codec
// or proprietary build tool in the runtime. Output needs input size + <=15
// bytes, and is consumed by the cartridge's original GSU decompressor.
[[nodiscard]] inline std::vector<std::uint8_t> crunch_reverse_literals(
        std::span<const std::uint8_t> input) {
    if (input.empty() || input.size()>65520U)
        throw std::invalid_argument("Literal reverse-crunched artwork must contain 1..65520 bytes");
    std::vector<std::uint8_t> bits;
    bits.reserve(input.size()*8+32);
    const auto field=[&](std::uint32_t value,unsigned count) {
        while (count) bits.push_back(static_cast<std::uint8_t>((value >> --count)&1U));
    };
    field(7,3); field(1,1); field(0,10); field(static_cast<std::uint32_t>(input.size()),18);
    for (auto it=input.rbegin();it!=input.rend();++it) field(*it,8);
    std::vector<std::uint8_t> output;
    output.reserve(input.size()+15);
    const auto word=[&](std::uint32_t value) {
        for (unsigned shift=32;shift;)
            output.push_back(static_cast<std::uint8_t>(value >> (shift-=8)));
    };
    const auto packed=[&](std::size_t begin,std::size_t count) {
        std::uint32_t value{};
        for (unsigned bit=0;bit<count;++bit) value |= std::uint32_t(bits[begin+bit]) << bit;
        return value;
    };
    const auto prefix=bits.size()&31U;
    for (auto end=bits.size();end>prefix;end-=32) word(packed(end-32,32));
    word(packed(0,prefix) | (1U << prefix));
    word(static_cast<std::uint32_t>(input.size()));
    return output;
}
} // namespace starfox::assets
