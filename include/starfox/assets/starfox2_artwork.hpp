#pragma once

#include "starfox/assets/rom.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace starfox::assets {
// Applies generated native tile/character deltas to a private source image.
// Replacement archives remain source-MDECRUNCH streams in previously empty
// LoROM banks. Exact guarded decrunch-address operands select each replacement.
void localize_starfox2_artwork(std::span<const std::uint8_t> source,
    std::vector<std::uint8_t>& output,const SymbolMap& symbols,std::uint8_t language);
}
