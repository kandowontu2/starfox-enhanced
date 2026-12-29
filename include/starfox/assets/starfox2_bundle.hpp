#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace starfox::assets {

inline constexpr auto starfox2_bundle_filename = "Starfox2-Assets.BIN";

struct Starfox2Import {
    std::vector<std::uint8_t> bundle;
    std::string source_name;
};

using Starfox2ResourceProvider = std::span<const std::uint8_t> (*)(int);

struct Starfox2BundlePayload {
    std::vector<std::uint8_t> rom;
    std::string symbols;
};

// The SF2 companion is independent of Original/EX. Embedded source deltas and
// matching symbols convert the user's retail cartridge into the source game.
// The resulting companion is never included in the executable/package. Copier
// headers are discarded; prototypes and modified cartridges are rejected.
[[nodiscard]] Starfox2Import prepare_starfox2_input(
    std::span<const std::uint8_t> input,
    Starfox2ResourceProvider resource);

// Validates the resource manifest, complete-file and source-payload checksums
// before returning the patched cartridge and matching symbols to the runtime.
[[nodiscard]] Starfox2BundlePayload decode_starfox2_bundle(
    std::span<const std::uint8_t> bytes,
    Starfox2ResourceProvider resource);

} // namespace starfox::assets
