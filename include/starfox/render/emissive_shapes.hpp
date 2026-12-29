#pragma once

#include "starfox/assets/rom.hpp"
#include <cstdint>
#include <unordered_set>

namespace starfox::render {

// Exact source shape-header symbols shared by SF1, EX and SF2. Never match
// name prefixes or truncate banked face/vertex/strategy symbols to 16 bits.
inline std::unordered_set<std::uint16_t> light_beam_shapes(const assets::SymbolMap& symbols) {
    std::unordered_set<std::uint16_t> result;
    for(const auto* name:{"LASERLINE","LASER_0","ELASER2","ELASER2_S2","ELASER2A",
        "PLAYERBEAM","RINGLASER","OVALBEAM",
        "BEAM_0","BEAM_1","BEAM_2","BEAM_0S","BEAM_1S","BEAM_2S",
        "BEAM_0M","BEAM_1M","BEAM_2M","BEAM_0B","BEAM_2B","BEAM_2L",
        "BEAM_0SPS","BEAM_1SPS","BEAM_2SPS",
        "WARP_LASER","WARP_LASER_LS","WARP_LASER_L","FIREBR"})
        for(const auto address:symbols.find(name))if(address>=0x8000U && address<=0xffffU)
            result.insert(static_cast<std::uint16_t>(address));
    return result;
}

// The nucleus's small legacy core is unlit, but is not a beam/weapon emitter.
// Solid dragon heads, launchers and other boss meshes remain ordinary models.
inline std::unordered_set<std::uint16_t> unlit_model_shapes(const assets::SymbolMap& symbols) {
    auto result=light_beam_shapes(symbols);
    for(const auto address:symbols.find("BOSS_8_0"))if(address>=0x8000U && address<=0xffffU)
        result.insert(static_cast<std::uint16_t>(address));
    return result;
}

}
