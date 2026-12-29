#pragma once
#include "starfox/audio/output_processor.hpp"
#include <cstdint>
#include <span>
#include <string>
struct SDL_AudioStream;
namespace starfox::vr {
class PcmOutput {
public:
    ~PcmOutput();
    PcmOutput()=default;
    PcmOutput(const PcmOutput&)=delete;
    PcmOutput& operator=(const PcmOutput&)=delete;
    bool open();
    bool set_active(bool);
    void set_options(audio::OutputOptions options) noexcept {processor_.set_options(options);}
    bool clear();
    bool push(std::span<const int16_t>);
    void close() noexcept;
    int queued_bytes() const noexcept;
    const std::string& status() const noexcept {return status_;}
private:
    SDL_AudioStream* stream_{};bool initialized_{},active_{};
    std::string status_;
    audio::OutputProcessor processor_;
    std::vector<std::int16_t> processed_;
};
}
