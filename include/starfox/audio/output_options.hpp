#pragma once

#include <algorithm>
#include <cstdint>

namespace starfox::audio {
enum class OutputMode : std::uint8_t { stereo, mono, surround };

struct OutputOptions {
    OutputMode mode{OutputMode::stereo};
    std::uint8_t master_volume{100};
    std::uint8_t stereo_width{100};
    bool night_mode{};
    friend bool operator==(const OutputOptions&,const OutputOptions&)=default;
};

inline OutputOptions sanitize_output_options(OutputOptions options) noexcept {
    if(static_cast<unsigned>(options.mode)>static_cast<unsigned>(OutputMode::surround))
        options.mode=OutputMode::stereo;
    options.master_volume=std::min<std::uint8_t>(options.master_volume,100);
    options.stereo_width=std::min<std::uint8_t>(options.stereo_width,150);
    return options;
}
}
