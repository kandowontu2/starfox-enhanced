#include "starfox/audio/output_processor.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace starfox::audio {
namespace {
constexpr double pi=3.14159265358979323846;
constexpr double crossfeed=0.18;
constexpr double crossfeed_cutoff=900.0;
constexpr double interaural_delay_seconds=0.00025;
constexpr double rear_delay_seconds=0.0025;
constexpr double rear_gain=0.4;
constexpr double rear_front_reduction=0.75;
constexpr double steering_seconds=0.005;
constexpr double night_threshold=11'000.0;
constexpr double night_ceiling=24'000.0;
constexpr double night_ratio=4.0;
constexpr double night_release_seconds=0.09;

std::int16_t pcm(double value) noexcept {
    // Truncate toward zero, including the half-LSB in an odd mono sum.
    return static_cast<std::int16_t>(std::clamp(value,-32768.0,32767.0));
}
}

OutputProcessor::OutputProcessor(std::uint32_t sample_rate) {set_sample_rate(sample_rate);}

void OutputProcessor::set_options(OutputOptions options) noexcept {
    options=sanitize_output_options(options);
    const bool clear=options.mode!=options_.mode || options.night_mode!=options_.night_mode;
    options_=options;
    if(clear)reset();
}

void OutputProcessor::set_sample_rate(std::uint32_t sample_rate) {
    if(sample_rate<8'000 || sample_rate>192'000)
        throw std::invalid_argument("Audio output sample rate must be 8000-192000 Hz");
    if(sample_rate_==sample_rate)return;
    sample_rate_=sample_rate;
    delay_frames_=std::clamp<std::size_t>(std::size_t(std::lround(sample_rate*interaural_delay_seconds)),1,side_delay_.size());
    rear_delay_frames_=std::clamp<std::size_t>(std::size_t(std::lround(sample_rate*rear_delay_seconds)),1,rear_delay_.size());
    lowpass_alpha_=1.0-std::exp(-2.0*pi*crossfeed_cutoff/sample_rate);
    steering_alpha_=1.0-std::exp(-1.0/(steering_seconds*sample_rate));
    release_coefficient_=std::exp(-1.0/(night_release_seconds*sample_rate));
    reset();
}

void OutputProcessor::configure(OutputOptions options,std::uint32_t sample_rate) {
    set_sample_rate(sample_rate);
    set_options(options);
}

void OutputProcessor::reset() noexcept {
    side_delay_.fill(0.0);delay_position_=0;side_lowpass_=0.0;night_gain_=1.0;
    rear_delay_.fill(0.0);rear_delay_position_=0;mid_power_=side_power_=0.0;
}

void OutputProcessor::process(std::span<const std::int16_t> input,std::vector<std::int16_t>& output) {
    if(input.size()%2)throw std::invalid_argument("Audio output requires complete stereo frames");
    if(input.empty()){output.clear();return;}
    // Preserve partially overlapping subspans before resizing their owner.
    // The normal separate-buffer and whole-buffer in-place paths need no copy.
    if(!output.empty() && !(input.data()==output.data() && input.size()==output.size())) {
        const auto in_begin=reinterpret_cast<std::uintptr_t>(input.data());
        const auto out_begin=reinterpret_cast<std::uintptr_t>(output.data());
        if(in_begin<out_begin+output.size()*sizeof(std::int16_t)
            && out_begin<in_begin+input.size_bytes()) {
            overlap_copy_.assign(input.begin(),input.end());input=overlap_copy_;
        }
    }
    output.resize(input.size());
    if(input.data()!=output.data())std::copy(input.begin(),input.end(),output.begin());
    if(options_==OutputOptions{})return; // Bit-exact, including -32768.

    const double width=double(options_.stereo_width)/100.0;
    const double volume=double(options_.master_volume)/100.0;
    for(std::size_t i=0;i<output.size();i+=2) {
        const double left=output[i],right=output[i+1];
        const double mid=(left+right)*0.5;
        const double source_side=(left-right)*0.5;
        double side=options_.mode==OutputMode::mono?0.0:source_side*width;
        double rear=0.0;
        if(options_.mode==OutputMode::surround) {
            mid_power_+=steering_alpha_*(mid*mid-mid_power_);
            side_power_+=steering_alpha_*(source_side*source_side-side_power_);
            if(mid_power_<1.0e-12)mid_power_=0.0;
            if(side_power_<1.0e-12)side_power_=0.0;
            const double power=mid_power_+side_power_;
            const double rear_weight=power>1.0e-9?std::clamp((side_power_-mid_power_)/power,0.0,1.0):0.0;
            side_lowpass_+=lowpass_alpha_*(side-side_lowpass_);
            if(std::abs(side_lowpass_)<1.0e-12)side_lowpass_=0.0;
            const double delayed=side_delay_[delay_position_];
            side_delay_[delay_position_]=side_lowpass_;
            delay_position_=(delay_position_+1U)%delay_frames_;
            // Apply the delayed opposite-ear correction to the difference
            // signal only. Identical L/R remain identical and uncoloured;
            // neither entire channel is polarity-inverted.
            side-=crossfeed*delayed;
            // Stereo matrix rear material appears in L-R. Give that derived
            // ambience a delayed common arrival instead of retaining a pure
            // L=-R output forever. Ordinary hard pans have equal mid/side
            // power, so they do not activate this rear steering.
            rear=rear_gain*rear_delay_[rear_delay_position_];
            rear_delay_[rear_delay_position_]=side_lowpass_*rear_weight;
            rear_delay_position_=(rear_delay_position_+1U)%rear_delay_frames_;
            side*=1.0-rear_front_reduction*rear_weight;
        }
        double out_left=mid+side+rear,out_right=mid-side+rear;
        if(options_.night_mode) {
            const double peak=std::max(std::abs(out_left),std::abs(out_right));
            const double target=peak>night_threshold
                ?std::min(night_ceiling,night_threshold+(peak-night_threshold)/night_ratio)/peak:1.0;
            // Instant linked attack prevents overshoot; bounded release keeps
            // stereo balance while returning smoothly toward unity gain.
            night_gain_=std::min(target,1.0-(1.0-night_gain_)*release_coefficient_);
            out_left*=night_gain_;out_right*=night_gain_;
        }
        output[i]=pcm(out_left*volume);output[i+1]=pcm(out_right*volume);
    }
}

}
