#pragma once

#include "starfox/audio/output_options.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace starfox::audio {

// One processor per stereo PCM stream. No resampling or channel-count change.
// Surround derives headphone virtual-speaker crossfeed and matrix rear
// ambience from existing stereo; it has no new object positions/channels.
class OutputProcessor {
public:
    explicit OutputProcessor(std::uint32_t sample_rate=32'000);
    void set_options(OutputOptions options) noexcept;
    // Accepts 8-192 kHz; changing rate resets DSP history, without resampling.
    void set_sample_rate(std::uint32_t sample_rate);
    void configure(OutputOptions options,std::uint32_t sample_rate);
    [[nodiscard]] const OutputOptions& options() const noexcept {return options_;}
    [[nodiscard]] std::uint32_t sample_rate() const noexcept {return sample_rate_;}
    // Call when clearing queued audio, loading a state or changing speed mode.
    void reset() noexcept;
    // Complete interleaved L/R frames only. Supports in-place input/output.
    // Options take effect immediately; state carries across chunk boundaries.
    void process(std::span<const std::int16_t> input,std::vector<std::int16_t>& output);

private:
    OutputOptions options_{};
    std::uint32_t sample_rate_{};
    std::array<double,64> side_delay_{};
    std::array<double,512> rear_delay_{};
    std::size_t delay_frames_{},delay_position_{};
    std::size_t rear_delay_frames_{},rear_delay_position_{};
    double side_lowpass_{},lowpass_alpha_{},release_coefficient_{},night_gain_{1.0};
    double mid_power_{},side_power_{},steering_alpha_{};
    std::vector<std::int16_t> overlap_copy_;
};

}
