#pragma once

#include "starfox/assets/rom.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace starfox::assets {

// Uses the existing Enhanced language IDs: English, Japanese, German, French,
// Spanish, English (Europe). Runs before CPU/GSU construction. The cartridge's
// own message layout, wrapping, control tokens and speaker/sound metadata stay
// in charge; translations replace text data and a compatible native font. A
// verified title-font address operand selects that font for menu/difficulty text.
[[nodiscard]] std::vector<std::uint8_t> localize_starfox2_rom(
    std::span<const std::uint8_t> rom,const SymbolMap& symbols,std::uint8_t language);

} // namespace starfox::assets
