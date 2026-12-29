#pragma once

#include "starfox/compat/bit_cast.hpp"
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace starfox::simulation {

// One bit per output byte in native memory order, leftmost pixel first.
// Shifting by a plane index never carries across byte boundaries.
inline std::array<std::uint8_t,8> starfox2_bitmap_row(std::uint8_t a,std::uint8_t b,
    std::uint8_t c,std::uint8_t d) noexcept {
    static constexpr auto plane=[] {
        std::array<std::uint64_t,256> table{};
        for(unsigned value=0;value<256;++value) {
            std::array<std::uint8_t,8> row{};
            for(unsigned x=0;x<8;++x)row[x]=(value>>(7-x))&1U;
            table[value]=starfox::bit_cast<std::uint64_t>(row);
        }
        return table;
    }();
    return starfox::bit_cast<std::array<std::uint8_t,8>>(
        plane[a] | (plane[b]<<1) | (plane[c]<<2) | (plane[d]<<3));
}

struct Starfox2Screen {
    std::uint16_t width{}, height{}, visible_height{};
    std::uint16_t x1{}, y1{}, x2{}, y2{}, palette1{}, palette2{};
    std::uint16_t blank_character{}, blank_palette{};
    bool two_screens{}, glasses{}, no_border{};
};

// Native form of SF2/MARIO/MSCREEN.MC's MSETUPSCREEN. SNES tilemaps are
// row-major, while the source's GSU bitmap characters advance by columns.
inline std::vector<std::uint16_t> starfox2_screen_tilemap(const Starfox2Screen& screen) {
    const unsigned columns = screen.width / 8, rows = screen.visible_height / 8;
    const unsigned stride = screen.height / 8;
    if (!columns || !rows || columns > 32 || rows > 32 || stride < rows
        || screen.width % 8 || screen.height % 8 || screen.visible_height % 8
        || screen.x1 + columns > 32 || screen.y1 + rows > 32
        || (screen.two_screens && (screen.x2 + columns > 32
            || screen.y2 < screen.y1 + rows || screen.y2 + rows > 32)))
        throw std::runtime_error("Invalid SF2 source screen dimensions");
    const auto blank = screen.no_border ? std::uint16_t{0xffff}
        : static_cast<std::uint16_t>(screen.blank_character
            * ((screen.two_screens || screen.glasses) ? 2 : 1) + screen.blank_palette);
    std::vector<std::uint16_t> output(screen.glasses && !screen.two_screens ? 2048 : 1024, blank);
    const auto draw = [&](unsigned base, unsigned x, unsigned y, unsigned character) {
        for (unsigned row = 0; row < rows; ++row)
            for (unsigned column = 0; column < columns; ++column)
                output[base + (y + row)*32 + x + column]
                    = static_cast<std::uint16_t>(character + row + column*stride);
    };
    draw(0,screen.x1,screen.y1,screen.palette1);
    if (screen.two_screens)
        draw(0,screen.x2,screen.y2,columns*stride + screen.palette2);
    else if (screen.glasses)
        draw(1024,screen.x1,screen.y1,columns*stride + screen.palette2);
    return output;
}
} // namespace starfox::simulation
