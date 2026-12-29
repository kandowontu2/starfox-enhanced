#pragma once

#include "starfox/assets/rom.hpp"
#include "starfox/input/input_latch.hpp"
#include "starfox/simulation/snes_ppu.hpp"
#include "starfox/simulation/starfox2_scene.hpp"
#include "starfox/simulation/wdc65816.hpp"
#include <chrono>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace starfox::simulation {

struct Starfox2Frame {
    // Source work can span multiple video frames. Pace this duration rather
    // than treating every TRANSFER call as a 20 Hz tick.
    std::chrono::nanoseconds duration{};
    std::vector<std::int16_t> audio;
};

// SF2 owns its source game flow, GSU jobs and four-port sound protocol. Input,
// PPU artwork and presentation still use the shared Enhanced adapters.
class Starfox2Session {
public:
    Starfox2Session(assets::RomImage rom, assets::SymbolMap symbols,
        std::span<const std::uint8_t> battery = {}, std::uint8_t language = 0,
        bool execution_diagnostics = false);
    Starfox2Session(assets::RomImage rom, assets::SymbolMap symbols,
        std::span<const std::uint8_t> battery, std::uint8_t language,
        bool execution_diagnostics, ExecutionPolicy policy);
    [[nodiscard]] ExecutionPolicy execution_policy() const noexcept;
    ~Starfox2Session();
    Starfox2Session(const Starfox2Session&) = delete;
    Starfox2Session& operator=(const Starfox2Session&) = delete;
    [[nodiscard]] Starfox2Frame advance(input::ButtonMask primary,
        input::ButtonMask secondary = 0);
    [[nodiscard]] const SnesPpuState& ppu_state() const noexcept;
    [[nodiscard]] const Starfox2SceneFrame& scene_frame() const noexcept;
    // FRIENDS.ASM draws the radio portrait and text after the model job.
    // Preserve the completed cartridge bitmap throughout opening and closing.
    [[nodiscard]] bool can_replace_bitmap() const {
        const auto mode = source_word("KW_GAMEMODE");
        // The title flyby runs under mode 0, separately from the campaign
        // cutscenes. Leave the static title and menu artwork to the PPU.
        // Game Over also animates model letters across the bitmap edge.
        // Never replace its static portrait/prompt without a layered job.
        return mode == 4 || ((mode == 0 || (mode == 3 && scene_frame().bitmap_layers_valid))
                && scene_frame().valid && !scene_frame().draws.empty())
            || (mode == 1 && (source_word("MESSAGECOUNT") & 255U) == 0);
    }
    [[nodiscard]] std::vector<std::uint8_t> battery_data() const;
    [[nodiscard]] std::uint16_t source_word(std::string_view name) const;
    [[nodiscard]] std::uint16_t source_ram_word(std::uint32_t address) const;
    void set_sf2_command_observer(Starfox2CommandObserver observer) noexcept;
    void set_execution_diagnostics(bool enabled) noexcept;
    void reset_execution_coverage() noexcept;
    [[nodiscard]] Wdc65816ExecutionCoverage cpu_execution_coverage() const noexcept;
    [[nodiscard]] SuperFxExecutionCoverage gsu_execution_coverage() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace starfox::simulation
