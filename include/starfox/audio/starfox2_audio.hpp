#pragma once

#include "starfox/simulation/wdc65816.hpp"
#include <cstdint>
#include <memory>
#include <vector>

namespace starfox::audio {

// SF2 uses a different command bus from SF1. Keep all four ports on its
// original SPC driver, including its $0f return-to-IPL command and ready flags.
class Starfox2Audio {
public:
    Starfox2Audio();
    ~Starfox2Audio();
    Starfox2Audio(const Starfox2Audio&) = delete;
    Starfox2Audio& operator=(const Starfox2Audio&) = delete;
    [[nodiscard]] simulation::Wdc65816ApuBus bus() noexcept;
    // Drain exactly the source time elapsed at the adapter's logical NTSC
    // clock. Port synchronization and this flush share one absolute epoch;
    // transfer boundaries may span a different number of video frames.
    [[nodiscard]] std::vector<std::int16_t> finish_at_cpu_cycle(std::uint64_t cycle);
    // Legacy headless-checker helper: advances a fixed 50 ms. Interactive SF2
    // sessions should use finish_at_cpu_cycle instead.
    [[nodiscard]] std::vector<std::int16_t> finish_frame();
    [[nodiscard]] bool driver_loaded() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace starfox::audio
